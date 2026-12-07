using System.Reflection;

namespace EasyEFI.App;

/// <summary>
/// 内嵌固件的探测结果。资源名与 Core 的 EmbeddedPayload 常量成对（LogicalName 在 csproj 里钉死为
/// EasyEFI.payload.img.gz / EasyEFI.payload.manifest.json）。
/// payload 尚未打包时（csproj 的 Exists() 守卫）这里是 Embedded=false，
/// UI 显示"未内嵌固件"并禁用开始刷写 —— 不能让用户对着一个空 exe 点确认。
/// </summary>
internal sealed record PayloadInfo(bool Embedded, string Detail, long? ImageBytes, string? Sha256, string? Git, string? BuiltAt)
{
    private static PayloadInfo? _cached;

    public static PayloadInfo Probe()
    {
        if (_cached is not null) return _cached;
        try
        {
            Assembly asm = Assembly.GetEntryAssembly() ?? Assembly.GetExecutingAssembly();
            if (!EmbeddedPayload.TryProbe(asm, out string why))
            {
                _cached = new PayloadInfo(false, why, null, null, null, null);
                return _cached;
            }
            EmbeddedPayload p = EmbeddedPayload.FromAssembly(asm);
            _cached = new PayloadInfo(true,
                $"内嵌固件就绪：{Formatters.Human(p.Manifest.ImageBytes)}，sha256={Formatters.Hash8(p.Manifest.Sha256)}，" +
                $"压缩={p.Manifest.Compressed}，builtAt={p.Manifest.BuiltAt}，git={p.Manifest.Git}",
                p.Manifest.ImageBytes, p.Manifest.Sha256, p.Manifest.Git, p.Manifest.BuiltAt);
        }
        catch (Exception ex)
        {
            _cached = new PayloadInfo(false, "内嵌固件探测异常: " + ex.Message, null, null, null, null);
        }
        return _cached;
    }

    /// <summary>--image 换了来源时清缓存，避免 UI 显示上一份镜像的信息。</summary>
    public static void Reset() => _cached = null;

    /// <summary>标题栏的固件标识：只用真实存在的 build 号，不编造版本号。</summary>
    public string FirmwareTag => Git is { Length: > 0 } g ? "固件 build " + g : "固件 build (未知)";
}

/// <summary>
/// 写盘来源的解析入口 —— "绝不先把镜像解压到 %TEMP% 再写盘"这条不变量在这里唯一可查：
/// 内嵌走 EmbeddedPayload（GZipStream 流式），--image 走 FilePayload（.gz 流式 / 裸 .img 直读）。
/// </summary>
internal static class PayloadStore
{
    public static PayloadInfo Probe() => PayloadInfo.Probe();

    /// <summary>返回本次要写的来源；拿不到就抛，让 UI 显示明确原因而不是静默禁用。</summary>
    public static IPayloadSource Resolve(Options opt)
    {
        if (opt.ImagePath is { Length: > 0 } p)
        {
            if (!File.Exists(p)) throw new FileNotFoundException("指定的镜像不存在", p);
            return new FilePayload(p);
        }
        if (Probe().Embedded) return EmbeddedPayload.FromEntryAssembly();
        throw new InvalidOperationException(
            "这个 exe 里没有内嵌固件（打包时 installer/payload 下没有 .img.gz）。" +
            "请重跑 installer/tools/pack-payload.ps1，或用 --image=<镜像路径> 指定磁盘上的镜像。" +
            "探测详情: " + Probe().Detail);
    }

    /// <summary>界面用的镜像文件名（内嵌路径固定叫 easyefi-integrated.img；--image 显示真实文件名）。</summary>
    public static string DisplayName(Options opt) =>
        opt.ImagePath is { Length: > 0 } p ? Path.GetFileName(p) : "easyefi-integrated.img";
}

/// <summary>
/// --target-file 的入口薄封装。Flasher.RunToFile 现已是公开 API —— 本单元原先用反射按
/// "参数个数 switch" 来接，签名一变就静默失配，是没必要的脆弱耦合，已删。
/// </summary>
internal static class CoreBridge
{
    /// <summary>
    /// 把镜像刷进一个当盘用的文件。imagePath 为空时用内嵌 payload 先落一份裸 .img 到临时目录
    /// —— 只有这条开发自测路径允许落地，真盘路径永远走 IPayloadSource 流式解压。
    /// </summary>
    public static FlashReport RunToFile(string? imagePath, string targetPath,
        long targetSize, IFlashObserver observer, CancellationToken cancel)
    {
        // --image 给了就用它；没给则把内嵌 payload 展开成裸 .img（仅这条自测路径允许落地）
        string image = imagePath ?? Materialize(targetPath)
            ?? throw new InvalidOperationException("既没给 --image，也没有可用的内嵌 payload");

        return Flasher.RunToFile(image, targetPath, targetSize, observer, cancel);
    }

    private static string? Materialize(string targetPath)
    {
        try
        {
            IPayloadSource src = PayloadStore.Resolve(
                new Options(false, false, null, null, 0, false, null));
            string tmp = Path.Combine(
                Path.GetDirectoryName(Path.GetFullPath(targetPath)) ?? Path.GetTempPath(),
                "easyefi-dev-image-" + Guid.NewGuid().ToString("N")[..8] + ".img");
            using (Stream s = src.OpenDecompressed())
            using (var fs = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20))
                s.CopyTo(fs, 1 << 22);
            AppLog.Ui("开发自测路径：内嵌 payload 已展开到 " + tmp + "（仅 --target-file 用，真盘流不落地）");
            return tmp;
        }
        catch (Exception ex)
        {
            AppLog.BadArgument("展开内嵌 payload 失败: " + ex.Message);
            return null;
        }
    }
}

using System.Globalization;

namespace EasyEFI.App;

/// <summary>窗口的五种运行态（原型顶部那条评审用的状态条在产品里不存在，但状态本身是产品的一部分）。</summary>
internal enum UiState
{
    /// <summary>没有可写的 U 盘（原型 chip "未插 U 盘"）。</summary>
    NoDisk,
    /// <summary>已选盘待确认（chip "已选盘 待确认"）。</summary>
    Ready,
    /// <summary>刷写中（chip "busy"）。</summary>
    Busy,
    /// <summary>完成（chip "ok"）。</summary>
    Done,
    /// <summary>失败（chip "err"）。</summary>
    Failed,
}

/// <summary>
/// UI 侧的纯逻辑：状态→可见区块、Core 步骤名→原型六阶段、失败分级、文案拼装。
/// 单独成文件是因为这几条映射表是"界面与契约的对齐点"，要能一眼看完、不掺任何控件代码。
/// </summary>
internal static class FlashModel
{
    // ================= 六阶段（名字与顺序照原型 .steps 那一行） =================

    public static readonly string[] StageTitles =
    [
        "身份校验", "解除占用", "写入镜像", "迁移备份 GPT", "扩容资料区", "分区校验",
    ];

    /// <summary>
    /// Core 的 FlashStep.Name（ASCII 点号名，见 Flasher.cs 的 run.Step 调用点）→ 阶段下标。
    /// 这是 App 唯一知道 Core 步骤语义的地方；Core 新增/改名步骤时只改这张表。
    /// 未登记的步骤归入 LastStageUnknownBelow = -1，UI 只写日志、不点亮任何阶段。
    /// </summary>
    private static readonly Dictionary<string, int> StepToStage = new(StringComparer.OrdinalIgnoreCase)
    {
        ["env.admin"] = 0,
        ["target.identity"] = 0,
        ["target.file"] = 0,
        ["payload.inspect"] = 0,
        ["gpt.toolkit"] = 0,
        ["image.hash"] = 0,
        ["disk.unlock"] = 1,
        ["image.write"] = 2,
        ["gpt.relocate"] = 3,
        ["gpt.verify"] = 3,
        ["storage.refresh"] = 4,
        ["ntfs.extend"] = 4,
        ["partition.hash"] = 5,
        ["content.spotcheck"] = 5,
        ["flash.done"] = 5,
    };

    public static int StageOf(string stepName) => StepToStage.TryGetValue(stepName, out int i) ? i : -1;

    // ================= 每个阶段的状态聚合 =================

    public static StageStatus[] NewStageStatuses()
    {
        var a = new StageStatus[StageTitles.Length];
        for (int i = 0; i < a.Length; i++) a[i] = StageStatus.Pending;
        return a;
    }

    /// <summary>
    /// 把一条 FlashStep 并进阶段数组。规则：
    /// Failed 一票否决；全部已上报项都 Ok/Skipped → Ok；只报了一部分 → Running；没报过 → Pending。
    /// 刻意不猜"下一步在跑什么"——Core 不发 Running 事件，靠已上报事实渲染才不会出现假进度。
    /// </summary>
    public static void Merge(StageStatus[] stages, FlashStepInfo step)
    {
        if (step.Name == "flash.done" && step.Status == StepStatus.Ok)
        {
            // 收尾事件：Core 已确认全流程走完，把还挂着的 Pending/Running 一律判成 Ok
            for (int i = 0; i < stages.Length; i++)
                if (stages[i] != StageStatus.Failed) stages[i] = StageStatus.Ok;
            return;
        }
        int idx = StageOf(step.Name);
        if (idx < 0) return;
        stages[idx] = step.Status switch
        {
            StepStatus.Failed => StageStatus.Failed,
            StepStatus.Ok or StepStatus.Skipped => MergeOk(stages[idx]),
            _ => StageStatus.Running,
        };
    }

    private static StageStatus MergeOk(StageStatus cur) => cur == StageStatus.Failed ? cur : StageStatus.Ok;

    /// <summary>进度百分比（写入镜像阶段的字节比；没字节进度时按阶段完成度给视觉进度）。</summary>
    public static int PercentFromBytes(long done, long total)
    {
        if (total <= 0) return 0;
        double p = (double)done / total * 100.0;
        return (int)Math.Clamp(p, 0, 100);
    }

    // ================= 失败分级 =================

    /// <summary>
    /// 失败分四类。用户明确要求"完成态之外还要区分整盘废了与已能引导"，
    /// 分类依据是失败步骤而不是错误文本（Core 在 gpt.relocate 之后才算真的动过盘）。
    /// </summary>
    public static FailClass Classify(IReadOnlyList<FlashStepInfo> steps, string? failure)
    {
        int failedStage = -1;
        string? failedName = null;
        foreach (FlashStepInfo s in steps)
        {
            if (s.Status != StepStatus.Failed) continue;
            failedStage = StageOf(s.Name);
            failedName = s.Name;
            break;
        }
        if (failedName is null)
        {
            // 没有 Failed 步骤但有 Failure 文本（取消、或最外层兜住的裸异常）→ 按保守口径判
            return failure is not null && failure.Contains("取消", StringComparison.Ordinal)
                ? FailClass.Cancelled
                : FailClass.Unknown;
        }
        return failedStage switch
        {
            // 0/1 阶段失败：镜像一个字都没写下去，盘上还是用户原来的数据
            0 or 1 => FailClass.Untouched,
            // 2 写入中、3 迁备份表：盘处于半刷状态
            2 or 3 => FailClass.HalfWritten,
            // 4 扩容资料区、5 分区校验里只有抽查失败时才走到这里；镜像已完整落盘
            4 => FailClass.BootableNotGrown,
            5 => failedName.Equals("partition.hash", StringComparison.OrdinalIgnoreCase)
                ? FailClass.ContentMismatch
                : FailClass.BootableSpotcheck,
            _ => FailClass.Unknown,
        };
    }

    public static int FirstFailedStage(IReadOnlyList<FlashStepInfo> steps)
    {
        foreach (FlashStepInfo s in steps)
            if (s.Status == StepStatus.Failed)
            {
                int i = StageOf(s.Name);
                if (i >= 0) return i;
            }
        return -1;
    }

    // ================= 文案 =================

    /// <summary>失败横幅的分段文案：标题行 + 定性说明 + 处置建议。照原型 err 态的写法，不吓用户重刷。</summary>
    public static (string Head, string Detail, string Remedy) FailureText(FailClass cls, int failedStage, string? failure)
    {
        string where = failedStage >= 0 ? "「" + StageTitles[failedStage] + "」" : "前置检查";
        string core = string.IsNullOrWhiteSpace(failure) ? "（Core 未给出原因，见详细日志）" : Trim(failure!);
        return cls switch
        {
            FailClass.Untouched => (
                "✖ 失败于" + where + "：目标盘一个字节都没被改写",
                "原因：" + core,
                "这块盘上的数据仍然完好。按上面原因处理后点\"重新检测\"再来一次即可；不需要重刷，也不会丢数据。"),
            FailClass.HalfWritten => (
                "✖ 失败于" + where + "：盘处于半刷状态",
                "原因：" + core,
                "半截分区表不能直接用来启动。处置顺序：换 USB 口（不过 hub）→ 重插 → 再点一次\"开始刷写\"" +
                "（每次都会先清布局再整盘重写，重复执行是安全的）。连清盘都失败才需要管理员终端里 diskpart clean。"),
            FailClass.BootableNotGrown => (
                "✖ 失败于" + where + "：盘已写好并可引导，只是资料区没扩成",
                "固件部分已经完整落盘并逐区校验过，" + core,
                "不用重刷，也不用格式化。资料区现在仍是镜像模板的原始容量，拔插一次让 Windows 重新认盘，" +
                "或在\"磁盘管理\"里把 TOOLKIT 卷扩展到现场可用大小即可。"),
            FailClass.BootableSpotcheck => (
                "✖ 失败于" + where + "：可引导，但资料区内容抽查没过",
                core,
                "P1/P2 已完整写入，能引导。先拔插重扫；若反复如此，重刷一次即可（幂等）。" +
                "别手工格式化 TOOLKIT，那会丢掉 launcher 配置。"),
            FailClass.ContentMismatch => (
                "✖ 失败于" + where + "：盘上内容与镜像不一致",
                core,
                "这属于写盘质量问题，别用这块盘启动关键机器。换 USB 口后重刷一次；" +
                "换口换盘仍复现，说明闪存主控可能进了写保护，报废它。"),
            FailClass.Cancelled => (
                "✖ 已取消",
                core,
                "取消发生在写入之后的话盘是半刷状态：再点一次\"开始刷写\"从头刷即可，重复执行是安全的。"),
            _ => (
                "✖ 失败：" + where,
                core,
                "先看详细日志定位是哪一步；%LOCALAPPDATA%\\EasyEFI\\installer.log 里有完整流水。"),
        };
    }

    /// <summary>
    /// 完成横幅。资料区容量直接引用 Core ntfs.extend 步骤的 Detail（那里已经算过磁盘/卷容量与盘符），
    /// App 不再自己解析 GPT，避免两套容量口径（实测 Get-Partition 的分区尺寸能比整盘还大 404 KB）。
    /// </summary>
    public static string DoneText(string? ntfsDetail)
    {
        string mid = string.IsNullOrWhiteSpace(ntfsDetail)
            ? "三分区内容已逐字节校验一致"
            : Trim(ntfsDetail!).TrimEnd(':', ' ');
        return "✔ 刷写完成 —— " + mid + "。安全弹出后重插即可从 U 盘启动。";
    }

    private static string Trim(string s)
    {
        s = s.Replace("\r\n", " ", StringComparison.Ordinal).Replace('\n', ' ').Trim();
        return s.Length <= 400 ? s : s[..400] + "…";
    }

    // ================= 确认文案（底栏勾选框，动态写入目标盘身份） =================

    /// <summary>
    /// 勾选框文案 = 前缀 + 目标盘身份（加粗）+ 后缀。原型：<b>磁盘 4（ERAZER F503, 29.7 GiB）</b>。
    /// 没有目标盘时不出现"磁盘 N"这种假数据。
    /// </summary>
    public static (string Prefix, string Target, string Suffix) AckText(DiskInfo? disk)
    {
        const string prefix = "我确认 ";
        const string suffix = "上的所有数据将被永久清除，且这不是我的系统盘或数据盘。";
        return disk is null
            ? (prefix, "目标盘（尚未检测到 U 盘）", suffix)
            : (prefix, $"磁盘 {disk.Number.ToString(CultureInfo.InvariantCulture)}（{disk.FriendlyName}, {Formatters.Gib(disk.Size)}）", suffix);
    }

    /// <summary>现有分区一行（⚠ 不能假设盘上已经是我们的三分区布局——实测这只 SanDisk 是 MBR 单 FAT32）。</summary>
    public static string ExistingPartitions(DiskInfo disk)
    {
        string style = disk.Style switch
        {
            PartitionStyle.GPT => "GPT",
            PartitionStyle.MBR => "MBR",
            PartitionStyle.Raw => "无分区表",
            _ => "布局未知",
        };
        string parts = disk.Volumes.Count == 0
            ? "无已挂载卷"
            : string.Join(" ", disk.Volumes.Select(v =>
            {
                string letter = v.DriveLetter is { } c && c != '\0' ? c + ":" : "";
                string name = string.IsNullOrWhiteSpace(v.Name) ? (v.FileSystem.Length > 0 ? v.FileSystem : "未命名") : v.Name;
                return $"{letter}{name}({(v.FileSystem.Length > 0 ? v.FileSystem : "?")})";
            }));
        return $"磁盘 {disk.Number.ToString(CultureInfo.InvariantCulture)} · {Formatters.Gib(disk.Size)} · {style} · 现有分区：{parts} → 全部将被清除";
    }

    /// <summary>二次确认弹窗的"将被清除的分区"一行：优先盘符，其次 GUID 路径省略形式。</summary>
    public static string ClearedVolumes(DiskInfo disk)
    {
        if (disk.Volumes.Count == 0) return $"（{disk.Style} 布局，无盘符卷）";
        return string.Join(" · ", disk.Volumes.Select(v =>
            v.DriveLetter is { } c && c != '\0'
                ? $"{c}: {v.Name}"
                : $"{v.Name}({v.FileSystem})"));
    }
}

internal enum StageStatus { Pending, Running, Ok, Failed }

internal enum FailClass
{
    Unknown,
    /// <summary>还没写盘，数据完好。</summary>
    Untouched,
    /// <summary>半刷状态，必须重刷。</summary>
    HalfWritten,
    /// <summary>镜像已完整落盘且校验过，只有资料区扩容没成——不许吓用户重刷。</summary>
    BootableNotGrown,
    /// <summary>同上，但 P3 文件抽查没过。</summary>
    BootableSpotcheck,
    /// <summary>盘上内容与镜像不符，当真失败处理。</summary>
    ContentMismatch,
    Cancelled,
}

/// <summary>IFlashObserver 事件的中立表示（App 内部用，Core 的类型不往控件层漏）。</summary>
internal readonly record struct FlashStepInfo(string Name, StepStatus Status, string? Detail);

/// <summary>显示格式化的唯一出口（容量、字节、哈希缩写）。</summary>
internal static class Formatters
{
    public static string Gib(long bytes) =>
        (bytes / (1024.0 * 1024.0 * 1024.0)).ToString("F2", CultureInfo.InvariantCulture) + " GiB";

    public static string Human(long bytes)
    {
        const double kb = 1024.0;
        if (bytes < 1024) return bytes.ToString(CultureInfo.InvariantCulture) + " B";
        if (bytes < 1024L * 1024) return (bytes / kb).ToString("F1", CultureInfo.InvariantCulture) + " KiB";
        if (bytes < 1024L * 1024 * 1024) return (bytes / (kb * kb)).ToString("F1", CultureInfo.InvariantCulture) + " MiB";
        return Gib(bytes);
    }

    /// <summary>分区容量：模板里是整数 MiB，就按 MiB 显示，别写成 0.06 GiB。</summary>
    public static string PartSize(long bytes) =>
        bytes % (1024L * 1024) == 0 && bytes < 1024L * 1024 * 1024
            ? (bytes / (1024L * 1024)).ToString(CultureInfo.InvariantCulture) + " MiB"
            : Human(bytes);

    public static string Bytes(long bytes) => bytes.ToString("N0", CultureInfo.InvariantCulture);

    /// <summary>弹窗/标题里的 8 位前缀（原型 "SHA-256 2c76254f"）。</summary>
    public static string Hash8(string? hex) => Short(hex, 8);

    /// <summary>对照表里的 4+…+4（原型 "f19c…a20b"）。</summary>
    public static string HashPair(string? hex)
    {
        if (string.IsNullOrEmpty(hex)) return "—";
        if (hex!.Length <= 8) return hex;
        return hex[..4] + "…" + hex[^4..];
    }

    /// <summary>完整哈希进 tooltip/日志，UI 上一律截断。</summary>
    public static string Short(string? hex, int n) =>
        string.IsNullOrEmpty(hex) ? "—" : (hex!.Length <= n ? hex : hex[..n] + "…");

    public static string Rate(double bytesPerSec) =>
        (bytesPerSec <= 0 ? 0 : bytesPerSec / (1024.0 * 1024.0)).ToString("F1", CultureInfo.InvariantCulture) + " MB/s";

    public static string Clock(TimeSpan t) =>
        t.TotalSeconds < 60
            ? t.TotalSeconds.ToString("F1", CultureInfo.InvariantCulture) + "s"
            : ((int)t.TotalMinutes).ToString(CultureInfo.InvariantCulture) + "m" +
              t.Seconds.ToString("D2", CultureInfo.InvariantCulture) + "s";

    public static string DiskLine(DiskInfo d) =>
        $"磁盘 {d.Number.ToString(CultureInfo.InvariantCulture)} · {d.FriendlyName} · {Gib(d.Size)}";
}

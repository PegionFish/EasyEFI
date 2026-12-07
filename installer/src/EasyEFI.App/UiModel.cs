namespace EasyEFI.App;

/// <summary>进度区的一次快照（标题 / 右侧数字 / 百分比 / 条带颜色 / 六阶段）。</summary>
internal sealed record ProgressInfo(string Title, string Numbers, double Percent, FillMode Fill, StageStatus[] Stages)
{
    public static ProgressInfo Idle() => new("准备就绪", "", 0, FillMode.Accent, FlashModel.NewStageStatuses());
}

internal enum FillMode { Accent, Done, Fail }

/// <summary>
/// 界面唯一的事实来源。控件层只读它、渲染它；状态迁移全部集中在这里发生，
/// 这样"五种状态各自怎么来"能在一个文件里看完，离屏渲染核对也只需要造一个 model。
/// </summary>
internal sealed class UiModel
{
    public UiState State { get; set; } = UiState.NoDisk;

    public IReadOnlyList<DiskView> Disks { get; set; } = [];
    public IReadOnlyList<DiskView> Rejected { get; set; } = [];
    public int? SelectedNumber { get; set; }
    public string? ScanError { get; set; }

    public bool AckChecked { get; set; }
    public PayloadInfo Payload { get; set; } = PayloadInfo.Probe();
    public string? ImageOverride { get; set; }

    public ProgressInfo Progress { get; set; } = ProgressInfo.Idle();
    public FlashOutcome? Outcome { get; set; }

    /// <summary>刷写中/完成/失败时卡片仍显示写的是哪块盘（原型 busy 态：变灰保留）。</summary>
    public DiskView? Selected =>
        SelectedNumber is { } n ? Disks.FirstOrDefault(d => d.Number == n) ?? Rejected.FirstOrDefault(d => d.Number == n) : null;

    public bool Busy => State == UiState.Busy;

    /// <summary>勾选框能不能动：刷写中锁定，其余可改（完成/失败保留上次勾选，方便直接重刷）。</summary>
    public bool AckEnabled => State is UiState.Ready or UiState.Done or UiState.Failed;

    public bool CanStart =>
        State is UiState.Ready or UiState.Done or UiState.Failed && AckChecked && Selected is not null && PayloadReady;

    public bool PayloadReady => Payload.Embedded || ImageOverride is { Length: > 0 };

    /// <summary>选中盘换了就作废勾选 —— 勾的是"确认磁盘 4"，切到磁盘 5 不能沿用。</summary>
    public void SelectDisk(int number)
    {
        if (SelectedNumber == number) return;
        SelectedNumber = number;
        AckChecked = false;
    }

    public void GoIdleFromScan()
    {
        if (Disks.Count == 0)
        {
            State = UiState.NoDisk;
            SelectedNumber = null;
            AckChecked = false;
            return;
        }
        if (SelectedNumber is null || Disks.All(d => d.Number != SelectedNumber))
            SelectedNumber = Disks[0].Number;
        State = UiState.Ready;
        AckChecked = false;
    }
}

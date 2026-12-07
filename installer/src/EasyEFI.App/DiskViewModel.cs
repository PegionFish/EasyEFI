using System.Globalization;

namespace EasyEFI.App;

/// <summary>一块候选盘在界面上的呈现所需的全部事实（已把 Core 的判定理由带上）。</summary>
internal sealed record DiskView(DiskInfo Disk, AccessVerdict Verdict)
{
    public int Number => Disk.Number;
    public bool Eligible => Verdict.Allowed;
    public string ComboText => Formatters.DiskLine(Disk);
    public string Subtitle => FlashModel.ExistingPartitions(Disk);
    public string DevicePath => @"\\.\PhysicalDrive" + Number.ToString(CultureInfo.InvariantCulture);

    /// <summary>卡片副标题里的总线徽标文案（"USB" 正常，其他走 warn 配色）。</summary>
    public bool BusIsUsb => Disk.BusType.Equals("USB", StringComparison.OrdinalIgnoreCase) ||
                            Disk.BusType.Equals("SD", StringComparison.OrdinalIgnoreCase);

    /// <summary>风险徽标：非 USB 或只读/离线时给出提示（Core 已把这些挡在 Eligible 之外）。</summary>
    public string? RiskBadge
    {
        get
        {
            if (!BusIsUsb) return "非 USB · " + Disk.BusType;
            if (Disk.IsReadOnly) return "只读";
            if (Disk.IsOffline) return "离线";
            return null;
        }
    }
}

/// <summary>
/// 磁盘枚举的 UI 门面：只做只读扫描 + 结果整理，绝不写任何盘。
/// 两个实测坑在这里处理：
///  1) 目标盘现状可能是 MBR 单分区（手上这只 SanDisk 就是），布局如实列出现有卷，不假设三分区；
///  2) 容量一律用 DiskInfo.Size（来自 IOCTL_DISK_GET_LENGTH_INFO），不用分区尺寸求和 ——
///     Get-Partition 对 hybrid-ISO 型 U 盘会报出比整盘还大的分区（实测大 404 KB）。
/// </summary>
internal sealed class DiskViewModel
{
    public IReadOnlyList<DiskView> Eligible { get; private set; } = [];
    public IReadOnlyList<DiskView> Rejected { get; private set; } = [];

    /// <summary>枚举本身失败的原因（权限/存储栈），与"没插盘"必须区分开。</summary>
    public string? ScanError { get; private set; }

    public bool HasEligible => Eligible.Count > 0;

    /// <summary>重扫。policy 由 Options 决定（默认只列 USB）。</summary>
    public void Rescan(TargetPolicy policy)
    {
        ScanError = null;
        try
        {
            var ok = new List<DiskView>();
            var no = new List<DiskView>();
            foreach (DiskCandidate c in DiskScanner.Scan(policy))
                (c.Eligible ? ok : no).Add(new DiskView(c.Disk, c.Verdict));
            // 盘号小的在前（重插后盘号会变，这里只保证同一次会话内的顺序稳定）
            Eligible = [.. ok.OrderBy(v => v.Number)];
            Rejected = [.. no.OrderBy(v => v.Number)];
        }
        catch (Exception ex)
        {
            // 契约：Enumerate 失败要抛，不许返回空列表冒充"没插 U 盘"
            Eligible = [];
            Rejected = [];
            ScanError = ex.GetType().Name + ": " + ex.Message;
        }
    }

    /// <summary>把被拒绝的盘写成给人看的理由（回答"为什么列表里没有我的盘"）。</summary>
    public string RejectSummary() => Summarize(Rejected);

    /// <summary>
    /// 理由文本的唯一生成处。静态化是因为主窗的空状态也要用它 —— 同一份格式化抄两遍，
    /// 迟早一边写了 bus 一边没写，排查时两边对不上。
    /// </summary>
    internal static string Summarize(IEnumerable<DiskView> rejected)
    {
        var list = rejected.ToList();
        if (list.Count == 0) return "没有其他物理盘。";
        return string.Join("\n", list.Select(v =>
            $"磁盘 {v.Number.ToString(CultureInfo.InvariantCulture)}（{v.Disk.FriendlyName}, {Formatters.Gib(v.Disk.Size)}, bus={v.Disk.BusType}）：{v.Verdict.Reason}"));
    }

    /// <summary>按盘号取当前事实（刷写前重新核对身份用；盘已拔出时抛）。</summary>
    public DiskInfo Refresh(int number, TargetPolicy policy) => DiskScanner.Get(number, policy);
}

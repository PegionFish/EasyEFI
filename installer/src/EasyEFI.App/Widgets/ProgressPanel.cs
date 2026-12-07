using System.Globalization;

namespace EasyEFI.App.Widgets;

/// <summary>
/// 进度区（原型 .stage[data-stage=prog]）：标题 + 右侧数字 + 圆角进度条 + 六个阶段药丸。
/// 整块自绘：阶段数量固定、状态只有四种，用一堆 Label 拼反而要处理换行与主题。
/// </summary>
internal sealed class ProgressPanel : Control
{
    private ProgressInfo _p = ProgressInfo.Idle();

    public ProgressPanel()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Bg;
    }

    public ProgressInfo Value
    {
        get => _p;
        set
        {
            _p = value;
            Invalidate();
            Parent?.PerformLayout();
        }
    }

    /// <summary>
    /// 布局用高度。宽度必须由调用方给（主窗在 Place 之前算好内容宽）：
    /// 用控件自己的 Width 会在首次布局时拿到默认 150px，阶段药丸被算成 6 行，高度直接翻倍。
    /// </summary>
    public int PreferredHeight(int width) =>
        Theme.Px(22) + Theme.Px(2) + Theme.Px(Theme.TrackH) + Theme.Px(10) + StageRows(width) * (Theme.Px(20) + Theme.Px(4));

    /// <summary>阶段药丸占几行 —— 与 OnPaint 的换行规则严格一致，否则高度算错会裁掉最后一行。</summary>
    private int StageRows(int width)
    {
        Font f = Theme.Ui(11.5);
        int x = 0, rows = 1;
        for (int i = 0; i < FlashModel.StageTitles.Length; i++)
        {
            int tw = Theme.Measure(FlashModel.StageTitles[i], f).Width + Theme.Px(18);
            if (x > 0 && x + tw > width) { rows++; x = 0; }
            x += tw + Theme.Px(6);
        }
        return rows;
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(BackColor);

        int y = 0;
        Theme.Text(g, _p.Title, Theme.Ui(14, true), Theme.Fg, new Rectangle(0, y, Theme.Px(320), Theme.Px(22)), ContentAlignment.MiddleLeft);
        Theme.Text(g, _p.Numbers, Theme.Ui(13), Theme.Dim, new Rectangle(Width - Theme.Px(340), y, Theme.Px(340), Theme.Px(22)), ContentAlignment.MiddleRight);
        y += Theme.Px(22) + Theme.Px(2);

        int trackH = Theme.Px(Theme.TrackH);
        Theme.FillRound(g, new Rectangle(0, y, Width, trackH), Theme.TrackBg, Theme.TrackH, null);
        int w = (int)(Width * Math.Clamp(_p.Percent, 0, 1));
        if (w > 0)
        {
            (Color a, Color b) = _p.Fill switch
            {
                FillMode.Done => (Theme.FillDoneA, Theme.FillDoneB),
                FillMode.Fail => (Theme.FillFailA, Theme.FillFailB),
                _ => (Theme.FillA, Theme.FillB),
            };
            Theme.FillGradient(g, new Rectangle(0, y, Math.Max(w, trackH), trackH), a, b, Theme.TrackH);
        }
        y += trackH + Theme.Px(10);

        Font f = Theme.Ui(11.5);
        int x = 0, rowH = Theme.Px(20);
        for (int i = 0; i < FlashModel.StageTitles.Length && i < _p.Stages.Length; i++)
        {
            string t = FlashModel.StageTitles[i];
            int tw = Theme.Measure(t, f).Width + Theme.Px(18);
            if (x > 0 && x + tw > Width) { x = 0; y += rowH + Theme.Px(4); }
            var r = new Rectangle(x, y, tw, rowH);
            (Color bg, Color line, Color fore) = _p.Stages[i] switch
            {
                StageStatus.Ok => (Theme.ChipOkBg, Theme.ChipOkLine, Theme.Ok),
                StageStatus.Running => (Theme.ChipRunBg, Theme.BadgeUsbLine, Theme.Accent),
                StageStatus.Failed => (Theme.ChipFailBg, Theme.ChipFailLine, Theme.Err),
                _ => (Theme.ChipBg, Theme.ChipLine, Theme.Dim),
            };
            Theme.FillRound(g, r, bg, Theme.RadiusChip, line);
            Theme.Text(g, t, f, fore, r, ContentAlignment.MiddleCenter);
            x += tw + Theme.Px(6);
        }
    }

    public void Rescale() => Invalidate();
}

/// <summary>
/// 完成态的三分区 SHA-256 对照表（原型 ok 态的 table，用户明确要求不许砍）。
/// 列：分区 / 容量 / 镜像 SHA-256 / 盘上 SHA-256 / 比对；数据来自 FlashReport.Partitions。
/// </summary>
internal sealed class PartitionTable : Control
{
    private IReadOnlyList<PartitionResult> _rows = [];

    private static readonly string[] Header = ["分区", "容量", "镜像 SHA-256", "盘上 SHA-256", "比对"];

    public PartitionTable()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Bg;
    }

    public IReadOnlyList<PartitionResult> Rows
    {
        get => _rows;
        set { _rows = value ?? []; Parent?.PerformLayout(); Invalidate(); }
    }

    private int RowH => Theme.Px(24);
    private int HeadH => Theme.Px(24);

    public int NaturalHeight() => HeadH + RowH * Math.Max(1, _rows.Count);

    /// <summary>
    /// 列宽比例。分区列要装得下 "P2 BOOTAA64"、容量列装得下 "256 MiB"，
    /// 之前按 17%/10% 分会把名字截成 "P2 BOOTAA…"（对照表是验收依据，不许截）。
    /// </summary>
    private int[] ColX() =>
    [
        0,
        (int)(Width * 0.22),
        (int)(Width * 0.33),
        (int)(Width * 0.56),
        (int)(Width * 0.79),
    ];

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(BackColor);
        int[] xs = ColX();
        Font head = Theme.Ui(12);
        Font cell = Theme.Ui(12);
        Font mono = Theme.Mono(12);

        int y = 0;
        for (int i = 0; i < Header.Length; i++)
        {
            int cw = ColWidth(xs, i, Width);
            Theme.Text(g, Header[i], head, Theme.Dim, new Rectangle(xs[i], y, cw - Theme.Px(8), HeadH), ContentAlignment.MiddleLeft);
        }
        using (var pen = new Pen(Theme.TableRowLine)) g.DrawLine(pen, 0, HeadH, Width, HeadH);
        y += HeadH;

        if (_rows.Count == 0)
        {
            Theme.Text(g, "（没有分区校验数据）", cell, Theme.Dim, new Rectangle(xs[0], y, Width, RowH), ContentAlignment.MiddleLeft);
            return;
        }

        for (int r = 0; r < _rows.Count; r++)
        {
            PartitionResult p = _rows[r];
            string name = "P" + (r + 1).ToString(CultureInfo.InvariantCulture) + " " + p.Name;
            Cell(0, name, cell, Theme.Fg);
            Cell(1, Formatters.PartSize(p.Bytes), cell, Theme.Muted);
            Cell(2, Formatters.HashPair(p.ImageHash), mono, Theme.MonoText);
            Cell(3, Formatters.HashPair(p.DiskHash), mono, Theme.MonoText);
            Cell(4, p.Matched ? "一致" : "不符", cell, p.Matched ? Theme.Ok : Theme.Err);

            using var pen = new Pen(Theme.TableRowLine);
            g.DrawLine(pen, 0, y + RowH, Width, y + RowH);
            y += RowH;
            continue;

            void Cell(int col, string text, Font fnt, Color color)
            {
                var rect = new Rectangle(xs[col], y, ColWidth(xs, col, Width) - Theme.Px(8), RowH);
                Theme.Text(g, Theme.Ellipsis(text, fnt, rect.Width), fnt, color, rect, ContentAlignment.MiddleLeft);
            }
        }
    }

    private static int ColWidth(int[] xs, int i, int total) => i + 1 < xs.Length ? xs[i + 1] - xs[i] : total - xs[i];

    /// <summary>LBA 区间与完整哈希：表格里只显示截断值，完整值给 tooltip。</summary>
    public string RowTooltip(int index)
    {
        if (index < 0 || index >= _rows.Count) return "";
        PartitionResult p = _rows[index];
        return $"{p.Name}  LBA {p.FirstLba.ToString(CultureInfo.InvariantCulture)}–{p.LastLba.ToString(CultureInfo.InvariantCulture)}" +
               $"  {Formatters.Bytes(p.Bytes)} B\n镜像 {p.ImageHash ?? "—"}\n盘上 {p.DiskHash ?? "—"}\n{(p.Matched ? "一致" : "不符")}";
    }

    public void Rescale() => Invalidate();
}

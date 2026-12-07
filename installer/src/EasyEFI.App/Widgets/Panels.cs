namespace EasyEFI.App.Widgets;

/// <summary>
/// 目标盘卡片（原型 .diskcard）：图标 + 型号 + 徽标 + 现有分区副标题 +（多盘时）右侧下拉框。
/// 刷写中变灰保留而不是隐藏 —— 用户要随时看得见正在写哪块盘。
/// </summary>
internal sealed class DiskCard : Control
{
    private readonly ComboBox _pick = new();
    private readonly List<DiskView> _candidates = [];
    private DiskView? _view;
    private bool _busy;
    private bool _suppress;

    public event Action<DiskView>? SelectionChanged;

    public DiskCard()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw | ControlStyles.ContainerControl, true);
        BackColor = Theme.Bg;

        _pick.DropDownStyle = ComboBoxStyle.DropDownList;
        _pick.FlatStyle = FlatStyle.Flat;
        _pick.DrawMode = DrawMode.OwnerDrawFixed;
        _pick.IntegralHeight = false;
        _pick.BackColor = Theme.Panel2;
        _pick.ForeColor = Theme.Fg;
        _pick.Visible = false;
        _pick.SelectedIndexChanged += (_, _) =>
        {
            if (_suppress) return;
            int i = _pick.SelectedIndex;
            if (i < 0 || i >= _candidates.Count) return;
            _view = _candidates[i];
            Invalidate();
            SelectionChanged?.Invoke(_view);
        };
        Controls.Add(_pick);
    }

    public DiskView? Current => _view;

    public void SetContent(IReadOnlyList<DiskView> candidates, DiskView? current, bool busy)
    {
        _candidates.Clear();
        _candidates.AddRange(candidates);
        _view = current;
        _busy = busy;

        _suppress = true;
        _pick.Items.Clear();
        foreach (DiskView v in _candidates) _pick.Items.Add(Formatters.DiskLine(v.Disk));
        int idx = current is null ? -1 : _candidates.FindIndex(v => v.Number == current.Number);
        if (idx >= 0) _pick.SelectedIndex = idx;
        _suppress = false;

        // 只有一块盘时下拉框没有意义（卡片已把身份写全），多块盘才给选择器
        _pick.Visible = _candidates.Count > 1 && !busy;
        _pick.Enabled = !busy;
        PerformLayout();
        Invalidate();
    }

    protected override void OnLayout(LayoutEventArgs e)
    {
        base.OnLayout(e);
        int cw = Theme.Px(214), ch = Theme.Px(26);
        _pick.Bounds = new Rectangle(Width - cw - Theme.Px(Theme.CardPadX), (Height - ch) / 2, cw, ch);
    }

    /// <summary>
    /// 卡片需要的高度。现有分区那行（"磁盘 4 · 29.72 GiB · MBR · 现有分区：G:(FAT32) …"）
    /// 在真盘上经常超一行 —— 高度必须按实际折行数算，否则副标题被裁掉，正是"如实列出现有分区"要求的东西。
    /// </summary>
    public int NaturalHeight(int width)
    {
        int pad = Theme.Px(Theme.CardPadX);
        int textW = Math.Max(Theme.Px(120), width - pad * 2 - Theme.Px(Theme.IconSize) - Theme.Px(14) - PickerRoom(width));
        Font subFont = Theme.Ui(12.5);
        string sub = _view?.Subtitle ?? "";
        int lines = sub.Length == 0 ? 1 : Math.Max(1, Math.Min(3, Theme.TextHeight(sub, subFont, textW) / Math.Max(1, Theme.Measure("Ag字", subFont).Height)));
        return Theme.Px(13) + Theme.Px(22) + Theme.Px(4) + lines * (Theme.Measure("Ag字", subFont).Height + Theme.Px(2)) + Theme.Px(12);
    }

    private int PickerRoom(int width) => _pick.Visible ? Theme.Px(214) + Theme.Px(12) : 0;

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(BackColor);
        var rect = new Rectangle(0, 0, Width, Height);
        Theme.FillRound(g, rect, Theme.Panel, Theme.RadiusCard, Theme.WinBorder);

        if (_busy)
        {
            // 原型的 opacity:.55 —— 叠一层背景色等效（控件仍可见，用户随时知道在写哪块盘）
            using var veil = new SolidBrush(Color.FromArgb(140, Theme.Bg));
            g.FillRectangle(veil, rect);
        }

        int pad = Theme.Px(Theme.CardPadX);
        int iconSize = Theme.Px(Theme.IconSize);
        var iconRect = new Rectangle(pad, (Height - iconSize) / 2, iconSize, iconSize);
        Theme.FillRound(g, iconRect, Theme.IconBg, 9, Theme.WinBorder);
        Theme.Text(g, "⛁", Theme.Ui(19), Theme.Muted, iconRect, ContentAlignment.MiddleCenter);

        int textX = pad + iconSize + Theme.Px(14);
        int pickerW = _pick.Visible ? _pick.Width + Theme.Px(12) : 0;
        int textW = Math.Max(Theme.Px(120), Width - textX - pad - pickerW);

        if (_view is null)
        {
            Theme.Text(g, "（无目标盘）", Theme.Ui(15, true), Theme.Dim,
                new Rectangle(textX, 0, textW, Height), ContentAlignment.MiddleLeft);
            return;
        }

        Font nameFont = Theme.Ui(15, true);
        string name = Theme.Ellipsis(_view.Disk.FriendlyName, nameFont, Math.Max(Theme.Px(60), textW - BadgeRoom()));
        // 名字整列宽绘制：按测量值收窄矩形会让 GDI 在左边界吃掉第一个字符
        var nameRect = new Rectangle(textX, Theme.Px(13), textW - BadgeRoom(), Theme.Px(22));
        Theme.Text(g, name, nameFont, Theme.Fg, nameRect, ContentAlignment.MiddleLeft);

        int bx = textX + Theme.Measure(name, nameFont).Width + Theme.Px(8);
        bx = DrawBadge(g, bx, Theme.Px(15),
            _view.BusIsUsb ? "USB" : _view.Disk.BusType,
            _view.BusIsUsb ? Theme.BadgeUsbText : Theme.BadgeRiskText,
            _view.BusIsUsb ? Theme.BadgeUsbLine : Theme.BadgeRiskLine,
            _view.BusIsUsb ? Theme.BadgeUsbBg : Theme.BadgeRiskBg);
        if (_view.RiskBadge is { } risk)
            DrawBadge(g, bx, Theme.Px(15), risk, Theme.BadgeRiskText, Theme.BadgeRiskLine, Theme.BadgeRiskBg);

        Font subFont = Theme.Ui(12.5);
        var subRect = new Rectangle(textX, Theme.Px(40), textW, Height - Theme.Px(44));
        Theme.TextWrapped(g, _view.Subtitle, subFont, Theme.Muted, subRect);
    }

    private int BadgeRoom()
    {
        if (_view is null) return 0;
        int n = _view.RiskBadge is null ? 1 : 2;
        return Theme.Px(56 * n + 10 * n);
    }

    private static int DrawBadge(Graphics g, int x, int y, string text, Color fore, Color line, Color bg)
    {
        Font f = Theme.Ui(11);
        int w = Theme.Measure(text, f).Width + Theme.Px(16);
        var r = new Rectangle(x, y, w, Theme.Px(18));
        Theme.FillRound(g, r, bg, 999, line);
        Theme.Text(g, text, f, fore, r, ContentAlignment.MiddleCenter);
        return x + w + Theme.Px(8);
    }

    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        _pick.DrawItem += PickDrawItem;
    }

    protected override void OnHandleDestroyed(EventArgs e)
    {
        _pick.DrawItem -= PickDrawItem;
        base.OnHandleDestroyed(e);
    }

    /// <summary>下拉项自绘：系统主题的白底/蓝字在深色窗口里太跳。</summary>
    private void PickDrawItem(object? sender, DrawItemEventArgs e)
    {
        if (e.Index < 0 || e.Index >= _pick.Items.Count) return;
        string text = _pick.Items[e.Index]?.ToString() ?? "";
        bool sel = (e.State & DrawItemState.Selected) != 0;
        using (var b = new SolidBrush(sel ? Theme.ChipRunBg : Theme.Panel2))
            e.Graphics.FillRectangle(b, e.Bounds);
        var r = new Rectangle(e.Bounds.X + Theme.Px(6), e.Bounds.Y, e.Bounds.Width - Theme.Px(10), e.Bounds.Height);
        Theme.Text(e.Graphics, text, Theme.Ui(13), sel ? Theme.Fg : Theme.Muted, r, ContentAlignment.MiddleLeft);
    }

    public void ApplyTheme()
    {
        _pick.Font = Theme.Ui(13);
        _pick.ItemHeight = Theme.Px(22);
        PerformLayout();
        Invalidate();
    }

    public void Rescale() => ApplyTheme();
}

/// <summary>空态框（原型 .empty）：转圈 + 一句话。</summary>
internal sealed class EmptyNotice : Control
{
    private readonly System.Windows.Forms.Timer _spinTimer = new() { Interval = 90 };
    private string _text = "";
    private bool _spin;
    private int _angle;

    public EmptyNotice()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Bg;
        _spinTimer.Tick += (_, _) => { _angle = (_angle + 30) % 360; Invalidate(); };
    }

    public string Message
    {
        get => _text;
        set { _text = value; Invalidate(); }
    }

    /// <summary>只有可见时才跑动画。扫描失败时停住，别让它看起来还在忙。</summary>
    public bool Spinning
    {
        get => _spin;
        set
        {
            _spin = value;
            _spinTimer.Enabled = value && Visible;
            Invalidate();
        }
    }

    protected override void OnVisibleChanged(EventArgs e)
    {
        base.OnVisibleChanged(e);
        _spinTimer.Enabled = _spin && Visible;
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(BackColor);
        var rect = new Rectangle(0, 0, Width, Height);
        Theme.FillRound(g, rect, Theme.Panel, Theme.RadiusCard, Theme.EmptyLine, dash: 1);

        int d = Theme.Px(14);
        int dotLineH = Theme.Measure("Ag字", Theme.Ui(13.5)).Height + Theme.Px(2);
        // 单行时等价于垂直居中；多行时圆点跟着第一行走，不会飘到整块中间
        var box = new RectangleF(Theme.Px(18), Theme.Px(8) + (dotLineH - d) / 2f, d, d);
        if (_spin)
        {
            using (var track = new Pen(Theme.SpinTrack, Math.Max(1.6f, Theme.Px(2f))))
                g.DrawEllipse(track, box);
            using var head = new Pen(Theme.Accent, Math.Max(1.6f, Theme.Px(2f)))
            { StartCap = System.Drawing.Drawing2D.LineCap.Round };
            g.DrawArc(head, box, _angle, 250);
        }
        else
        {
            using var b = new SolidBrush(Theme.SpinTrack);
            g.FillEllipse(b, box.X + d / 3f, box.Y + d / 3f, d / 1.5f, d / 1.5f);
        }

        var text = new Rectangle((int)box.Right + Theme.Px(10), Theme.Px(8),
            Width - (int)box.Right - Theme.Px(28), Height - Theme.Px(16));
        Theme.TextWrapped(g, _text, Theme.Ui(13.5), Theme.Muted, text);
    }

    /// <summary>
    /// 消息折行后的自然高度（主窗布局用）。
    /// 主窗原先把这个控件的高度写死 Px(54)，于是"检测到 N 块盘，但没有一块合格 + 逐盘理由"
    /// 这种多行消息被裁得只剩第一行的头顶——恰恰是最需要看清理由的时候看不清。
    /// </summary>
    public int NaturalHeight(int width)
    {
        // 左右各让出：图标位 Px(18)+Px(14)，文字起点 Px(10)，右边距 Px(28)
        int textW = Math.Max(Theme.Px(120), width - Theme.Px(18 + 14 + 10 + 28));
        int lineH = Theme.Measure("Ag字", Theme.Ui(13.5)).Height + Theme.Px(2);
        int lines = 0;
        foreach (string para in (_text ?? string.Empty).Split('\n'))
        {
            int x = 0, n = 1;
            foreach (string unit in Theme.WrapUnits(para))
            {
                int uw = Theme.Measure(unit, Theme.Ui(13.5)).Width;
                if (unit != " " && x + uw > textW && x > 0) { n++; x = 0; }
                x += uw;
            }
            lines += n;
        }
        return Math.Max(1, lines) * lineH + Theme.Px(16);
    }

    public void Rescale() => Invalidate();
}

/// <summary>内嵌固件信息行（原型 .imgline）：上下细线，左边描述右边哈希。</summary>
internal sealed class InfoLine : Control
{
    private string _left = "", _right = "";

    public InfoLine()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Bg;
    }

    public void Set(string left, string right)
    {
        _left = left;
        _right = right;
        Invalidate();
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(BackColor);
        using (var pen = new Pen(Theme.Hairline))
        {
            g.DrawLine(pen, 0, 0, Width, 0);
            g.DrawLine(pen, 0, Height - 1, Width, Height - 1);
        }

        Font f = Theme.Ui(12.5);
        int rightW = Theme.Measure(_right, Theme.Mono(12)).Width + Theme.Px(16);
        var leftRect = new Rectangle(Theme.Px(2), 0, Math.Max(Theme.Px(60), Width - rightW - Theme.Px(8)), Height);
        Theme.Text(g, Theme.Ellipsis(_left, f, leftRect.Width), f, Theme.Muted, leftRect, ContentAlignment.MiddleLeft);
        Theme.Text(g, _right, Theme.Mono(12), Theme.MonoText,
            new Rectangle(Width - rightW, 0, rightW - Theme.Px(2), Height), ContentAlignment.MiddleRight);
    }

    public void Rescale() => Invalidate();
}

/// <summary>
/// 结果横幅（原型 .result.ok / .result.err）：标题 + 定性说明 + 处置建议。
/// 高度按内容算（失败文案长短不一），主窗布局据此排后面的控件。
/// </summary>
internal sealed class Banner : Control
{
    private string _head = "", _detail = "", _remedy = "";
    private readonly bool _ok;

    public Banner(bool ok)
    {
        _ok = ok;
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Bg;
    }

    public void Set(string head, string detail, string remedy)
    {
        _head = head;
        _detail = detail;
        _remedy = remedy;
        Parent?.PerformLayout();
        Invalidate();
    }

    public int NaturalHeight(int width)
    {
        int textW = width - Theme.Px(28);
        int h = Theme.Px(22);
        h += Theme.TextHeight(_head, Theme.Ui(13, true), textW);
        if (_detail.Length > 0) h += Theme.Px(3) + Theme.TextHeight(_detail, Theme.Ui(12.5), textW);
        if (_remedy.Length > 0) h += Theme.Px(3) + Theme.TextHeight(_remedy, Theme.Ui(12.5), textW);
        return h;
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(BackColor);
        var rect = new Rectangle(0, 0, Width, Height);
        Theme.FillRound(g, rect, _ok ? Theme.ChipOkBg : Theme.ChipFailBg, Theme.RadiusPanel,
            _ok ? Theme.ChipOkLine : Theme.ChipFailLine);

        Color fore = _ok ? Theme.OkText : Theme.ErrText;
        int x = Theme.Px(14), y = Theme.Px(11), textW = Width - Theme.Px(28);

        Font headFont = Theme.Ui(13, true);
        int hh = Theme.TextHeight(_head, headFont, textW);
        Theme.TextWrapped(g, _head, headFont, fore, new Rectangle(x, y, textW, hh));
        y += hh;

        Font bodyFont = Theme.Ui(12.5);
        if (_detail.Length > 0)
        {
            y += Theme.Px(3);
            int dh = Theme.TextHeight(_detail, bodyFont, textW);
            Theme.TextWrapped(g, _detail, bodyFont, fore, new Rectangle(x, y, textW, dh));
            y += dh;
        }
        if (_remedy.Length > 0)
        {
            y += Theme.Px(3);
            int rh = Theme.TextHeight(_remedy, bodyFont, textW);
            Theme.TextWrapped(g, _remedy, bodyFont, Blend(fore, Theme.Muted, 0.35f), new Rectangle(x, y, textW, rh));
        }
    }

    private static Color Blend(Color a, Color b, float t) => Color.FromArgb(
        (int)(a.R * (1 - t) + b.R * t), (int)(a.G * (1 - t) + b.G * t), (int)(a.B * (1 - t) + b.B * t));

    public void Rescale() => Invalidate();
}

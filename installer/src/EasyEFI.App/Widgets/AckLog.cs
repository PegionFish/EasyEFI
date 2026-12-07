using System.Drawing.Drawing2D;

namespace EasyEFI.App.Widgets;

/// <summary>
/// 底栏勾选行（原型 .foot label.chk）。文案三段：前缀 + 目标盘身份（加粗）+ 后缀，
/// 目标盘身份必须是"当前选中的那块盘"，换盘即变（这是确认门槛的全部意义）。
/// 用 CheckBox 的位图绘制而不是标准控件：标准 CheckBox 画不出深色底上的 accent-color 勾选框。
/// </summary>
internal sealed class AckRow : Control
{
    private bool _checked;
    private bool _enabled = true;
    private bool _hover;
    private string _prefix = "我确认 ", _target = "目标盘", _suffix = "上的所有数据将被永久清除。";
    private const int Box = 15;
    private const int GapPx = 9;

    public event Action<bool>? CheckedChanged;

    public AckRow()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Bg;
        Cursor = Cursors.Hand;
        TabStop = true;
        Size = new Size(Theme.Px(470), Theme.Px(40));
    }

    public bool Checked
    {
        get => _checked;
        set
        {
            if (_checked == value) return;
            _checked = value;
            Invalidate();
        }
    }

    public bool AckEnabled
    {
        get => _enabled;
        set { if (_enabled == value) return; _enabled = value; Invalidate(); }
    }

    public void SetText(string prefix, string target, string suffix)
    {
        _prefix = prefix;
        _target = target;
        _suffix = suffix;
        Invalidate();
    }

    protected override void OnMouseDown(MouseEventArgs e)
    {
        if (_enabled && e.Button == MouseButtons.Left) Toggle();
        base.OnMouseDown(e);
    }

    protected override void OnKeyDown(KeyEventArgs e)
    {
        if (e.KeyCode == Keys.Space && _enabled) { Toggle(); e.Handled = true; }
        base.OnKeyDown(e);
    }

    protected override bool IsInputKey(Keys keyData) => keyData == Keys.Space || base.IsInputKey(keyData);

    private void Toggle()
    {
        _checked = !_checked;
        CheckedChanged?.Invoke(_checked);
        Invalidate();
    }

    protected override void OnMouseEnter(EventArgs e) { _hover = true; Invalidate(); base.OnMouseEnter(e); }
    protected override void OnMouseLeave(EventArgs e) { _hover = false; Invalidate(); base.OnMouseLeave(e); }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(Theme.Bg);
        int d = Theme.Px(Box);
        var box = new Rectangle(0, Theme.Px(2), d, d);

        using (var path = Theme.RoundRect(box, Theme.Px(3)))
        {
            if (_checked)
            {
                g.SmoothingMode = SmoothingMode.AntiAlias;
                using var b = new SolidBrush(_enabled ? Theme.Accent : Theme.DisabledBtnBg);
                g.FillPath(b, path);
            }
            using var pen = new Pen(_checked ? Theme.Accent : (_hover && _enabled ? Theme.Muted : Theme.Line),
                Math.Max(1f, Theme.Px(1f)));
            g.DrawPath(pen, path);
            g.SmoothingMode = SmoothingMode.Default;
        }
        if (_checked)
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using var p = new Pen(Color.White, Math.Max(1.4f, Theme.Px(1.7f)))
            { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round };
            float s = d / (float)Box;
            g.DrawLines(p,
            [
                new PointF(box.X + 3.2f * s, box.Y + 7.8f * s),
                new PointF(box.X + 6.1f * s, box.Y + 10.6f * s),
                new PointF(box.X + 11.8f * s, box.Y + 4.6f * s),
            ]);
            g.SmoothingMode = SmoothingMode.Default;
        }

        int x = d + Theme.Px(GapPx);
        DrawWrappedText(g, x, box.Top - Theme.Px(1), Width - x);
    }

    /// <summary>
    /// 勾选文案折行后的高度（主窗布局用）。
    /// 不在 OnPaint 里改 Height —— 绘制改尺寸会造成"每次重绘都长一截"的反馈循环。
    /// </summary>
    public int NaturalHeight(int width)
    {
        int textW = Math.Max(Theme.Px(120), width - Theme.Px(15 + 9));
        int lineH = Theme.Measure("Ag字", Theme.Ui(12.5)).Height + Theme.Px(2);
        return CountLines(textW) * lineH + Theme.Px(4);
    }

    private int CountLines(int textW)
    {
        Font plain = Theme.Ui(12.5);
        Font bold = Theme.Ui(12.5, true);
        int lines = 1, x = 0;
        foreach ((string text, Font f) in new[] { (_prefix, plain), (_target, bold), (_suffix, plain) })
            foreach (string unit in Theme.WrapUnits(text))
            {
                int uw = Theme.Measure(unit, f).Width;
                if (unit != " " && x + uw > textW && x > 0) { lines++; x = 0; }
                x += uw;
            }
        return lines;
    }

    /// <summary>两段字重的折行：先按"词"排队，遇到目标段换粗体与前景色。</summary>
    private void DrawWrappedText(Graphics g, int x0, int y0, int maxWidth)
    {
        Font plain = Theme.Ui(12.5);
        Font bold = Theme.Ui(12.5, true);
        Color plainC = _enabled ? Theme.Muted : Theme.Dim;
        Color boldC = _enabled ? Theme.Fg : Theme.DisabledBtnFg;

        var runs = new List<(string Text, Font F, Color C)>
        {
            (_prefix, plain, plainC),
            (_target, bold, boldC),
            (_suffix, plain, plainC),
        };

        int x = x0, y = y0;
        int lineH = Theme.Measure("Ag字", plain).Height + Theme.Px(2);
        foreach ((string text, Font f, Color c) in runs)
        {
            foreach (string unit in Theme.WrapUnits(text))
            {
                int uw = Theme.Measure(unit, f).Width;
                if (unit != " " && x + uw > x0 + maxWidth && x > x0)
                {
                    x = x0;
                    y += lineH;
                }
                TextRenderer.DrawText(g, unit, f, new Rectangle(x, y, uw + Theme.Px(2), lineH), c,
                    TextFormatFlags.NoPadding | TextFormatFlags.SingleLine | TextFormatFlags.NoPrefix);
                x += uw;
            }
        }
    }

    public void Rescale() => Size = new Size(Theme.Px(470), Theme.Px(40));
}

/// <summary>
/// 可折叠详细日志（原型 details.log）：summary 行点击展开/收起，正文等宽字体、按行追加、自动滚到底。
/// 用真 TextBox 而不是自绘：选中复制与滚动条交给系统，日志排查时能直接拷。
/// </summary>
internal sealed class LogPanel : Control
{
    private readonly TextBox _body = new();
    private bool _expanded;
    private const int HeaderH = 30;
    private const int BodyH = 150;
    private bool _autoScroll = true;
    private int _lines;

    public LogPanel()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw | ControlStyles.ContainerControl, true);
        BackColor = Theme.LogBg;
        Size = new Size(Theme.Px(672), Theme.Px(HeaderH));

        _body.Multiline = true;
        _body.ReadOnly = true;
        _body.ScrollBars = ScrollBars.Vertical;
        _body.BorderStyle = BorderStyle.None;
        _body.BackColor = Theme.LogBg;
        _body.ForeColor = Theme.LogText;
        _body.Font = Theme.Mono(11.5);
        _body.TabStop = true;
        _body.HideSelection = true;
        _body.Visible = false;
        _body.WordWrap = true;
        Controls.Add(_body);

        _body.MouseWheel += (_, e) => { if (e.Delta < 0) _autoScroll = false; };
    }

    public bool Expanded
    {
        get => _expanded;
        set
        {
            if (_expanded == value) return;
            _expanded = value;
            _body.Visible = value;
            Size = new Size(Width, Theme.Px(value ? HeaderH + BodyH : HeaderH));
            LayoutBody();
            if (value) ScrollToEnd();
            Parent?.PerformLayout();
            Invalidate();
        }
    }

    public int LineCount => _lines;

    private void LayoutBody()
    {
        int pad = Theme.Px(14);
        _body.Bounds = new Rectangle(pad, Theme.Px(HeaderH), Width - pad * 2, Theme.Px(BodyH) - Theme.Px(12));
        _body.Font = Theme.Mono(11.5);
    }

    protected override void OnSizeChanged(EventArgs e) { base.OnSizeChanged(e); LayoutBody(); }

    protected override void OnMouseDown(MouseEventArgs e)
    {
        if (e.Button == MouseButtons.Left && e.Y <= Theme.Px(HeaderH)) Expanded = !Expanded;
        base.OnMouseDown(e);
    }

    public void Append(string line)
    {
        if (IsHandleCreated && InvokeRequired) { BeginInvoke(new Action(() => Append(line))); return; }
        _lines++;
        // 上限保护：一次刷盘正常几千行，超了就丢头部（完整流水在 installer.log 里）
        if (_lines > 6000)
        {
            _body.Clear();
            _lines = 1;
            _body.AppendText("[日志面板已截断，完整内容见 %LOCALAPPDATA%\\EasyEFI\\installer.log]" + Environment.NewLine);
        }
        _body.AppendText(line + Environment.NewLine);
        if (_autoScroll) ScrollToEnd();
        Invalidate();
    }

    public void Clear()
    {
        if (IsHandleCreated && InvokeRequired) { BeginInvoke(new Action(Clear)); return; }
        _body.Clear();
        _lines = 0;
        Invalidate();
    }

    private void ScrollToEnd()
    {
        if (!_expanded) return;
        _body.SelectionStart = _body.TextLength;
        _body.ScrollToCaret();
    }

    public void Rescale()
    {
        Size = new Size(Width, Theme.Px(Expanded ? HeaderH + BodyH : HeaderH));
        LayoutBody();
        Invalidate();
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        var rect = new Rectangle(0, 0, Width, Height);
        Theme.FillRound(g, rect, Theme.LogBg, Theme.RadiusPanel, Theme.Hairline);

        Font f = Theme.Ui(12.5);
        string arrow = _expanded ? "▾" : "▸";
        string label = _lines == 0 ? "详细日志" : $"详细日志（{_lines} 行）";
        int x = Theme.Px(14);
        int w = Theme.Measure(arrow, f).Width;
        Theme.Text(g, arrow, f, Theme.Dim, new Rectangle(x, 0, w + Theme.Px(2), Theme.Px(HeaderH)), ContentAlignment.MiddleLeft);
        Theme.Text(g, label, f, Theme.Muted, new Rectangle(x + w + Theme.Px(6), 0, Width - x - w - Theme.Px(6), Theme.Px(HeaderH)), ContentAlignment.MiddleLeft);
    }
}

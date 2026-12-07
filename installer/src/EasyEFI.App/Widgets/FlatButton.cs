using System.Drawing.Drawing2D;

namespace EasyEFI.App.Widgets;

/// <summary>原型里的三种按钮：primary（蓝）、ghost（描边）、danger（红）。</summary>
internal enum FlatButtonKind { Primary, Ghost, Danger }

/// <summary>
/// 自绘按钮。继承 Button 而不是 ButtonBase：只有 Button 实现 IButtonControl，
/// 弹窗的 AcceptButton/CancelButton 才认它（默认按钮必须是"取消"，这是防手滑的一部分）。
/// 像素全部由 OnPaint 决定（UserPaint），不留系统主题的边框/背景。
/// </summary>
internal sealed class FlatButton : Button
{
    private readonly FlatButtonKind _kind;
    private bool _hover;
    private bool _pressed;
    private Size _want;

    public FlatButton(string text, FlatButtonKind kind)
    {
        _kind = kind;
        Text = text;
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw | ControlStyles.SupportsTransparentBackColor, true);
        BackColor = Color.Transparent;
        FlatStyle = FlatStyle.Flat;
        FlatAppearance.BorderSize = 0;
        TabStop = true;
        Cursor = Cursors.Hand;
        Margin = new Padding(0);
        AutoSize = false;
        UseMnemonic = false;
        UpdateSize();
    }

    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public bool BusyIndicator { get; set; }

    /// <summary>换文案（同步重算尺寸）。不覆写 Control.Text：基类的 Text 是可空语义，覆写会引入不一致。</summary>
    public void SetLabel(string text)
    {
        base.Text = text;
        UpdateSize();
    }

    /// <summary>原型 padding/font-size：primary 11x26 / 14.5px，ghost 9x18 / 13px，danger 10x22 / 14px。</summary>
    private void UpdateSize()
    {
        (int padX, int padY, double fontPx, bool bold) = _kind switch
        {
            FlatButtonKind.Primary => (26, 11, 14.5, true),
            FlatButtonKind.Danger => (22, 10, 14, true),
            _ => (18, 9, 13, false),
        };
        Font = Theme.Ui(fontPx, bold);
        Size t = Theme.Measure(Text ?? "", Font);
        _want = new Size(Theme.Px(padX * 2) + t.Width + Theme.Px(2), Theme.Px(padY * 2) + t.Height + Theme.Px(2));
        Size = _want;
    }

    /// <summary>布局用尺寸（PreferredSize 是基类只读的启发值，这里给自绘按钮的真实值）。</summary>
    public Size WantSize => _want;

    public void ApplyTheme() => UpdateSize();

    protected override void OnMouseEnter(EventArgs e) { _hover = true; Invalidate(); base.OnMouseEnter(e); }
    protected override void OnMouseLeave(EventArgs e) { _hover = false; _pressed = false; Invalidate(); base.OnMouseLeave(e); }
    protected override void OnMouseDown(MouseEventArgs e) { if (e.Button == MouseButtons.Left) _pressed = true; Invalidate(); base.OnMouseDown(e); }
    protected override void OnMouseUp(MouseEventArgs e) { _pressed = false; Invalidate(); base.OnMouseUp(e); }
    protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.Clear(Parent?.BackColor ?? Theme.Bg);

        bool enabled = Enabled;
        Rectangle r = new(0, 0, Width, Height);
        float radius = Theme.Px(_kind == FlatButtonKind.Ghost ? 8 : 9);

        Color back, fore;
        switch (_kind)
        {
            case FlatButtonKind.Primary:
                back = !enabled ? Theme.DisabledBtnBg : _pressed ? Darken(Theme.Accent, 0.88f) : _hover ? Lighten(Theme.Accent, 1.10f) : Theme.Accent;
                fore = enabled ? Color.White : Theme.DisabledBtnFg;
                break;
            case FlatButtonKind.Danger:
                back = !enabled ? Theme.DisabledBtnBg : _pressed ? Darken(Theme.Err, 0.88f) : _hover ? Lighten(Theme.Err, 1.08f) : Theme.Err;
                fore = Color.White;
                break;
            default:
                back = Color.Transparent;
                fore = enabled ? (_hover ? Theme.Fg : Theme.Muted) : Theme.Dim;
                break;
        }

        if (_kind == FlatButtonKind.Ghost)
        {
            Theme.FillRound(g, r, back, 8, enabled ? Theme.Line : Theme.Hairline);
        }
        else
        {
            if (enabled && !_pressed)
            {
                // 原型 primary 有 box-shadow: 0 6px 18px #1c4b9a55 —— 用几层半透明圆角近似
                for (int i = 3; i >= 1; i--)
                {
                    var sh = new Rectangle(r.X, r.Y + (int)Theme.Px(i * 1f), r.Width, r.Height);
                    using var p = Theme.RoundRect(sh, radius);
                    using var b = new SolidBrush(Color.FromArgb(22, back.R, back.G, back.B));
                    var old = g.SmoothingMode;
                    g.SmoothingMode = SmoothingMode.AntiAlias;
                    g.FillPath(b, p);
                    g.SmoothingMode = old;
                }
            }
            using (var path = Theme.RoundRect(r, radius))
            {
                var old = g.SmoothingMode;
                g.SmoothingMode = SmoothingMode.AntiAlias;
                if (_kind == FlatButtonKind.Primary && enabled)
                {
                    using var lb = new LinearGradientBrush(new RectangleF(r.X, r.Y, r.Width, r.Height),
                        Lighten(back, 1.05f), Darken(back, 0.97f), 90f);
                    g.FillPath(lb, path);
                }
                else
                {
                    using var b = new SolidBrush(back);
                    g.FillPath(b, path);
                }
                g.SmoothingMode = old;
            }
        }

        if (Focused && enabled)
        {
            using var pen = new Pen(Color.FromArgb(150, Theme.Accent), Math.Max(1f, Theme.Px(1.5f)));
            using var path = Theme.RoundRect(new RectangleF(r.X + 1, r.Y + 1, r.Width - 2, r.Height - 2), radius);
            g.DrawPath(pen, path);
        }

        int dx = BusyIndicator ? Theme.Px(10) : 0;
        var textRect = new Rectangle(r.X + dx, r.Y, r.Width - dx, r.Height);
        Theme.Text(g, Text, Font, fore, textRect, ContentAlignment.MiddleCenter);

        if (BusyIndicator)
        {
            // 刷写中按钮变"取消"时的 spinner：一小段旋转弧
            int d = Theme.Px(11);
            var box = new RectangleF(r.X + (r.Width - d) / 2f - Theme.Px(4), r.Y + (r.Height - d) / 2f, d, d);
            var old = g.SmoothingMode;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using var pen = new Pen(fore, Math.Max(1.4f, Theme.Px(1.6f))) { StartCap = LineCap.Round, EndCap = LineCap.Round };
            g.DrawArc(pen, box, (int)(Environment.TickCount / 12 % 360), 260);
            g.SmoothingMode = old;
        }
    }


    private static Color Lighten(Color c, float f) => Color.FromArgb(c.A,
        (int)Math.Min(255, c.R * f), (int)Math.Min(255, c.G * f), (int)Math.Min(255, c.B * f));

    private static Color Darken(Color c, float f) => Lighten(c, f > 1 ? 1 / f : f);

    /// <summary>DPI 变化时由主窗调用（字体缓存已按新 K 重建）。</summary>
    public void Rescale() => UpdateSize();
}

using System.Drawing.Drawing2D;
using System.Collections.Concurrent;

namespace EasyEFI.App;

/// <summary>
/// 深色自绘主题。取值 1:1 来自 installer/mockup/ui-prototype.html 的 :root 变量与组件样式，
/// 改配色只改这里（UI 代码不许再出现裸 Color/字号）。
/// 尺寸单位是 96 DPI 下的逻辑像素（与原型 CSS px 对应），绘制/布局一律过 Px() 缩放。
/// </summary>
internal static class Theme
{
    // ---------- 原型 :root 变量 ----------
    public static readonly Color Bg = FromHex("#0d1016");
    public static readonly Color Panel = FromHex("#161a22");
    public static readonly Color Panel2 = FromHex("#1d222c");
    public static readonly Color Line = FromHex("#2a3140");
    public static readonly Color Fg = FromHex("#e8ecf4");
    public static readonly Color Muted = FromHex("#8b95a9");
    public static readonly Color Dim = FromHex("#5e6779");
    public static readonly Color Accent = FromHex("#4c8dff");
    public static readonly Color Ok = FromHex("#22c39a");
    public static readonly Color Warn = FromHex("#e0a63c");
    public static readonly Color Err = FromHex("#f2555a");

    // ---------- 组件级派生色（原型里写死在规则中的那些） ----------
    public static readonly Color WinBorder = FromHex("#303849");
    public static readonly Color BarTop = FromHex("#1a1f28");
    public static readonly Color BarBottom = FromHex("#141821");
    public static readonly Color Hairline = FromHex("#212837");      // border-top/bottom of .imgline
    public static readonly Color IconBg = FromHex("#1f2530");
    public static readonly Color BadgeUsbText = Accent;
    public static readonly Color BadgeUsbLine = FromHex("#26456f");
    public static readonly Color BadgeUsbBg = FromHex("#132033");
    public static readonly Color BadgeRiskText = Warn;
    public static readonly Color BadgeRiskLine = FromHex("#5c471f");
    public static readonly Color BadgeRiskBg = FromHex("#241c0f");
    public static readonly Color EmptyLine = FromHex("#394254");
    public static readonly Color SpinTrack = FromHex("#39425a");
    public static readonly Color TrackBg = FromHex("#1c2230");
    public static readonly Color FillA = FromHex("#3b7cec");
    public static readonly Color FillB = FromHex("#5aa2ff");
    public static readonly Color FillDoneA = FromHex("#1ea887");
    public static readonly Color FillDoneB = FromHex("#2ecfa6");
    public static readonly Color FillFailA = FromHex("#c8434a");
    public static readonly Color FillFailB = FromHex("#f2555a");
    public static readonly Color ChipBg = FromHex("#151a23");
    public static readonly Color ChipLine = FromHex("#212837");
    public static readonly Color ChipRunBg = FromHex("#12203a");
    public static readonly Color ChipOkBg = FromHex("#0f2a23");
    public static readonly Color ChipOkLine = FromHex("#1c4a3d");
    public static readonly Color ChipFailBg = FromHex("#2a1215");
    public static readonly Color ChipFailLine = FromHex("#5c2429");
    public static readonly Color OkText = FromHex("#8ce6c4");
    public static readonly Color ErrText = FromHex("#f7a7aa");
    public static readonly Color MonoText = FromHex("#b9c4d8");
    public static readonly Color TableRowLine = FromHex("#1f2632");
    public static readonly Color LogBg = FromHex("#0a0d13");
    public static readonly Color LogText = FromHex("#7f8a9e");
    public static readonly Color ModalLine = FromHex("#3a2730");
    public static readonly Color WhoBg = FromHex("#12151c");
    public static readonly Color DisabledBtnBg = FromHex("#232a37");
    public static readonly Color DisabledBtnFg = FromHex("#4d5768");
    public static readonly Color Shadow = Color.FromArgb(90, 0, 0, 0);

    // ---------- 度量（原型 CSS px） ----------
    public const int WinW = 720;
    public const int BodyPadX = 24;
    public const int BodyPadTop = 22;
    public const int BodyPadBottom = 24;
    public const int Gap = 16;
    public const int RadiusWin = 12;
    public const int RadiusCard = 10;
    public const int RadiusPanel = 9;
    public const int RadiusChip = 6;
    public const int RadiusModal = 14;
    public const int CardPadX = 16;
    public const int CardPadY = 14;
    public const int IconSize = 42;
    public const int TrackH = 8;

    /// <summary>全局缩放（PrimaryScreen DPI / 96）。主窗在 DpiChanged 时更新并重排。</summary>
    public static float K { get; private set; } = 1f;

    public static void SetScale(float deviceDpi)
    {
        float k = deviceDpi <= 0 ? 1f : deviceDpi / 96f;
        if (Math.Abs(k - K) < 0.001f) return;
        K = k;
        _fonts.Clear();
    }

    public static int Px(int logical) => (int)Math.Round(logical * K);
    public static float Px(float logical) => logical * K;

    public static Color FromHex(string hex)
    {
        // 只支持 #rrggbb（原型 CSS 里唯一的长格式）；带 alpha 的两位后缀在这里用不上
        string s = hex.StartsWith('#') ? hex[1..] : hex;
        if (s.Length == 3) s = new string([s[0], s[0], s[1], s[1], s[2], s[2]]);
        int r = Parse2(s.AsSpan(0, 2));
        int g = Parse2(s.AsSpan(2, 2));
        int b = Parse2(s.AsSpan(4, 2));
        return Color.FromArgb(r, g, b);

        static int Parse2(ReadOnlySpan<char> hex) =>
            int.Parse(hex, System.Globalization.NumberStyles.HexNumber, System.Globalization.CultureInfo.InvariantCulture);
    }

    // ---------- 字体 ----------
    private static readonly ConcurrentDictionary<(int px100, bool bold, bool mono), Font> _fonts = new();

    private static readonly string[] UiDisplayFamilies =
    [
        "Segoe UI Variable Display",
        "Segoe UI Semibold",
        "Segoe UI",
    ];

    private static readonly string[] MonoFamilies = ["Cascadia Mono", "Cascadia Code", "Consolas"];

    /// <summary>
    /// 界面字体。cssPx 用原型里的 px 值（可以是 12.5 这种小数），按百分位取整进缓存。
    /// 优先 Segoe UI Variable Display（Win11 的标题/正文族，与原型第一个候选一致），
    /// 缺失时退 Segoe UI；中文靠 GDI 字体链接落到 Microsoft YaHei。
    /// </summary>
    public static Font Ui(double cssPx, bool bold = false) => FontFor(cssPx, bold, mono: false, UiDisplayFamilies);

    public static Font Mono(double cssPx, bool bold = false) => FontFor(cssPx, bold, mono: true, MonoFamilies);

    private static Font FontFor(double cssPx, bool bold, bool mono, string[] candidates)
    {
        var key = ((int)Math.Round(cssPx * 100), bold, mono);
        return _fonts.GetOrAdd(key, _ =>
        {
            float sizePt = (float)(cssPx * 72.0 / 96.0) * K;
            FontStyle style = bold ? FontStyle.Bold : FontStyle.Regular;
            foreach (string fam in candidates)
            {
                if (IsInstalled(fam))
                {
                    try { return new Font(fam, sizePt, style, GraphicsUnit.Point); }
                    catch (ArgumentException) { /* 家族名可用但实例化失败，继续下一个候选 */ }
                }
            }
            return new Font(FontFamily.GenericSansSerif, sizePt, style, GraphicsUnit.Point);
        });
    }

    private static readonly ConcurrentDictionary<string, bool> _installed = new(StringComparer.OrdinalIgnoreCase);

    private static bool IsInstalled(string family) =>
        _installed.GetOrAdd(family, f =>
        {
            try
            {
                using var probe = new Font(f, 9f, FontStyle.Regular, GraphicsUnit.Point);
                return string.Equals(probe.FontFamily.Name, f, StringComparison.OrdinalIgnoreCase);
            }
            catch (ArgumentException)
            {
                return false;
            }
        });

    // ---------- 绘制助手 ----------
    public static GraphicsPath RoundRect(RectangleF r, float radius)
    {
        var path = new GraphicsPath();
        if (radius <= 0f)
        {
            path.AddRectangle(r);
            path.CloseFigure();
            return path;
        }
        float d = Math.Min(radius * 2f, Math.Min(r.Width, r.Height));
        float x = r.X, y = r.Y;
        // 四段角弧：GraphicsPath 自动用直线连接相邻弧的端点，所以只需要按顺时针摆 4 个角
        path.AddArc(x, y, d, d, 180f, 90f);
        path.AddArc(x + r.Width - d, y, d, d, 270f, 90f);
        path.AddArc(x + r.Width - d, y + r.Height - d, d, d, 0f, 90f);
        path.AddArc(x, y + r.Height - d, d, d, 90f, 90f);
        path.CloseFigure();
        return path;
    }

    /// <summary>画圆角面板（填充 + 可选 1px 描边），对应原型的 background/border/border-radius。</summary>
    public static void FillRound(Graphics g, Rectangle r, Color fill, int radiusLogical, Color? border = null, int dash = 0)
    {
        RectangleF rf = new(r.X + 0.5f, r.Y + 0.5f, r.Width - 1f, r.Height - 1f);
        using (var path = RoundRect(rf, Px(radiusLogical)))
        {
            if (fill.A > 0)
            {
                var old = g.SmoothingMode;
                g.SmoothingMode = SmoothingMode.AntiAlias;
                using var b = new SolidBrush(fill);
                g.FillPath(b, path);
                g.SmoothingMode = old;
            }
            if (border is { } bc)
            {
                using var pen = new Pen(bc, Math.Max(1f, Px(1f)));
                var old = g.SmoothingMode;
                g.SmoothingMode = SmoothingMode.AntiAlias;
                if (dash != 0)
                {
                    pen.DashStyle = DashStyle.Custom;
                    pen.DashPattern = [6f, 4f];
                }
                g.DrawPath(pen, path);
                g.SmoothingMode = old;
            }
        }
    }

    /// <summary>水平线性渐变填充（进度条 fill / 主按钮阴影那种）。</summary>
    public static void FillGradient(Graphics g, Rectangle r, Color left, Color right, int radiusLogical)
    {
        if (r.Width <= 0 || r.Height <= 0) return;
        using var path = RoundRect(new RectangleF(r.X, r.Y, r.Width, r.Height), Px(radiusLogical));
        var old = g.SmoothingMode;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        using var lb = new LinearGradientBrush(new RectangleF(r.X, r.Y, Math.Max(1f, r.Width), r.Height), left, right, 0f);
        g.FillRectangle(lb, r.X, r.Y, r.Width, r.Height);
        g.SmoothingMode = old;
    }

    public static void Text(Graphics g, string s, Font font, Color color, Rectangle bounds, ContentAlignment align, bool noPrefix = true)
    {
        var flags = TextFormatFlags.NoPadding | TextFormatFlags.VerticalCenter;
        flags |= align switch
        {
            ContentAlignment.TopLeft or ContentAlignment.MiddleLeft or ContentAlignment.BottomLeft => TextFormatFlags.Left,
            ContentAlignment.TopRight or ContentAlignment.MiddleRight or ContentAlignment.BottomRight => TextFormatFlags.Right,
            _ => TextFormatFlags.HorizontalCenter,
        };
        if (noPrefix) flags |= TextFormatFlags.NoPrefix;
        TextRenderer.DrawText(g, s, font, bounds, color, flags);
    }

    public static Size Measure(string s, Font font) =>
        TextRenderer.MeasureText(s, font, new Size(int.MaxValue, int.MaxValue),
            TextFormatFlags.NoPadding | TextFormatFlags.SingleLine | TextFormatFlags.NoPrefix);

    /// <summary>单行截断（型号名可能很长）。</summary>
    public static string Ellipsis(string s, Font font, int maxWidth)
    {
        if (Measure(s, font).Width <= maxWidth) return s;
        var sb = new System.Text.StringBuilder(s);
        while (sb.Length > 1 && Measure(sb + "…", font).Width > maxWidth) sb.Length--;
        return sb + "…";
    }

    /// <summary>按中文/英文词边界折行后的所需高度（横幅、副标题这类多行文本用）。</summary>
    public static int TextHeight(string s, Font font, int width)
    {
        if (s.Length == 0 || width <= 0) return 0;
        return TextRenderer.MeasureText(s, font, new Size(width, int.MaxValue),
            TextFormatFlags.WordBreak | TextFormatFlags.NoPadding).Height;
    }

    public static void TextWrapped(Graphics g, string s, Font font, Color color, Rectangle bounds)
    {
        if (s.Length == 0) return;
        TextRenderer.DrawText(g, s, font, bounds, color,
            TextFormatFlags.WordBreak | TextFormatFlags.NoPadding | TextFormatFlags.Top |
            TextFormatFlags.Left | TextFormatFlags.NoPrefix);
    }

    /// <summary>按词切分（中英文混排够用：空格 + 每个 CJK 字符都是可断点）。</summary>
    public static List<string> WrapUnits(string s)
    {
        var units = new List<string>();
        var sb = new System.Text.StringBuilder();
        foreach (char ch in s)
        {
            if (ch == ' ')
            {
                if (sb.Length > 0) { units.Add(sb.ToString()); sb.Clear(); }
                units.Add(" ");
                continue;
            }
            if (IsBreakable(ch) && sb.Length > 0)
            {
                units.Add(sb.ToString());
                sb.Clear();
            }
            sb.Append(ch);
        }
        if (sb.Length > 0) units.Add(sb.ToString());
        return units;

        static bool IsBreakable(char ch) =>
            ch >= 0x4E00 && ch <= 0x9FFF ||                       // CJK 统一表意文字
            ch is '，' or '。' or '；' or '：' or '、' or '）' or '（' or '「' or '」' or '—';
    }
}

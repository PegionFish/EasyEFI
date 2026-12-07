using System.Drawing.Drawing2D;
using System.Globalization;
using EasyEFI.App.Widgets;

namespace EasyEFI.App;

/// <summary>
/// 二次确认弹窗（原型 .mask/.modal）。字段照原型：目标盘号+设备路径 / 型号 / 容量字节数 / 序列号 / 将被清除的分区与盘符。
/// 这是勾选框之后的第二道门槛（契约「关键不变量」第 4 条：勾选 + 二次弹窗，不是手打 ERASE）。
/// 默认按钮是"取消"，Esc 即取消；危险按钮不接 Enter，避免顺手回车就抹盘。
/// </summary>
internal sealed class ConfirmDialog : Form
{
    private readonly DiskView _view;
    private readonly FlatButton _no;
    private readonly FlatButton _yes;
    private readonly List<(string Key, string Val)> _rows;

    public ConfirmDialog(DiskView view, string? extraWarning)
    {
        _view = view;
        FormBorderStyle = FormBorderStyle.None;
        StartPosition = FormStartPosition.CenterParent;
        ShowInTaskbar = false;
        MinimizeBox = false;
        MaximizeBox = false;
        BackColor = Theme.Bg;
        KeyPreview = true;
        DoubleBuffered = true;
        Text = "确认抹除整块磁盘？";

        DiskInfo d = view.Disk;
        _rows =
        [
            ("目标", $"磁盘 {d.Number.ToString(CultureInfo.InvariantCulture)} · {view.DevicePath}"),
            ("型号", d.FriendlyName),
            ("容量", $"{Formatters.Gib(d.Size)} ({Formatters.Bytes(d.Size)} B)"),
            ("序列号", string.IsNullOrWhiteSpace(d.SerialNumber) ? "（设备未上报序列号）" : d.SerialNumber!),
            ("将被清除的分区", FlashModel.ClearedVolumes(d)),
        ];
        if (extraWarning is { Length: > 0 } w) _rows.Add(("注意", w));

        _no = new FlatButton("取消", FlatButtonKind.Ghost);
        _no.Click += (_, _) => { DialogResult = DialogResult.Cancel; Close(); };
        _yes = new FlatButton("仍然抹除并刷写", FlatButtonKind.Danger);
        _yes.Click += (_, _) => { DialogResult = DialogResult.OK; Close(); };
        Controls.AddRange([_no, _yes]);

        AcceptButton = _no;
        CancelButton = _no;
        ClientSize = new Size(Theme.Px(480), Theme.Px(300));
        Load += (_, _) => LayoutAll();
    }

    private void LayoutAll()
    {
        int padX = Theme.Px(24);
        int bodyTop = Theme.Px(22);
        int h = bodyTop + Theme.Px(26) + Theme.Px(40) + RowBlockHeight() + Theme.Px(16) + Theme.Px(40) + Theme.Px(22);
        ClientSize = new Size(Theme.Px(480), h);

        using var path = Theme.RoundRect(new RectangleF(0, 0, ClientSize.Width, ClientSize.Height), Theme.Px(Theme.RadiusModal));
        Region = new Region(path);

        int by = h - Theme.Px(22) - _yes.Height;
        _yes.Location = new Point(ClientSize.Width - padX - _yes.Width, by);
        _no.Location = new Point(_yes.Left - Theme.Px(10) - _no.Width, by);
        _no.Focus();
    }

    private int RowBlockHeight()
    {
        int w = ClientSize.Width - Theme.Px(48) - Theme.Px(28) - Theme.Px(120);
        int h = Theme.Px(24);
        foreach ((string _, string val) in _rows)
            h += Math.Max(Theme.Px(22), Theme.TextHeight(val, Theme.Ui(12.5, true), Math.Max(Theme.Px(60), w)) + Theme.Px(4));
        return h;
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        base.OnPaint(e);
        Graphics g = e.Graphics;
        g.Clear(Theme.Bg);
        var full = new Rectangle(0, 0, ClientSize.Width, ClientSize.Height);
        Theme.FillRound(g, full, Theme.Panel, Theme.RadiusModal, Theme.ModalLine);

        int x = Theme.Px(24), y = Theme.Px(22);

        // 标题（原型 .modal h2：⚠ + 17px semibold）
        Font title = Theme.Ui(17, true);
        Theme.Text(g, "⚠", title, Theme.Err, new Rectangle(x, y, Theme.Px(26), Theme.Px(26)), ContentAlignment.MiddleLeft);
        Theme.Text(g, "确认抹除整块磁盘？", title, Theme.Fg,
            new Rectangle(x + Theme.Px(26), y, ClientSize.Width - x - Theme.Px(26), Theme.Px(26)), ContentAlignment.MiddleLeft);
        y += Theme.Px(26) + Theme.Px(4);

        Font sub = Theme.Ui(13);
        Theme.TextWrapped(g, "这一步不可撤销。写入前请再核对一次盘符与型号。", sub, Theme.Muted,
            new Rectangle(x, y, ClientSize.Width - x * 2, Theme.Px(20)));
        y += Theme.Px(20) + Theme.Px(14);

        // 字段块（原型 .who）
        int blockH = RowBlockHeight();
        var block = new Rectangle(x, y, ClientSize.Width - x * 2, blockH);
        Theme.FillRound(g, block, Theme.WhoBg, Theme.RadiusPanel, Theme.Line);

        int textX = block.X + Theme.Px(14);
        int valX = textX + Theme.Px(120);
        int valW = block.Right - Theme.Px(14) - valX;
        int ry = block.Y + Theme.Px(10);
        foreach ((string k, string v) in _rows)
        {
            int rowH = Math.Max(Theme.Px(18), Theme.TextHeight(v, Theme.Ui(12.5, true), valW));
            Theme.Text(g, k, Theme.Ui(12.5), Theme.Dim, new Rectangle(textX, ry, Theme.Px(116), rowH), ContentAlignment.TopLeft);
            Theme.TextWrapped(g, v, Theme.Ui(12.5, true), Theme.Fg, new Rectangle(valX, ry, valW, rowH));
            ry += rowH + Theme.Px(4);
        }
    }

    protected override void OnKeyPress(KeyPressEventArgs e)
    {
        // 回车不触发危险按钮（AcceptButton 已指向取消，这里再兜一层防手滑）
        if (e.KeyChar is '\r' or '\n') { e.Handled = true; DialogResult = DialogResult.Cancel; Close(); return; }
        base.OnKeyPress(e);
    }

    /// <summary>高 DPI 变化时重算圆角区域与控件位置。</summary>
    protected override void OnDpiChanged(DpiChangedEventArgs e)
    {
        Theme.SetScale(e.DeviceDpiNew);
        LayoutAll();
        Invalidate();
        base.OnDpiChanged(e);
    }

    public static bool Confirm(IWin32Window owner, DiskView view, string? extraWarning)
    {
        using var dlg = new ConfirmDialog(view, extraWarning);
        return dlg.ShowDialog(owner) == DialogResult.OK;
    }
}

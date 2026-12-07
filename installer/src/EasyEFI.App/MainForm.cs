using System.Globalization;
using EasyEFI.App.Widgets;

namespace EasyEFI.App;

/// <summary>
/// 极简单页主窗（原型 .win：720 宽，自上而下 目标盘卡片 → 内嵌固件信息行 → 进度区 →
/// 可折叠日志 → 底栏）。无分页、无向导；五种状态是同一个页面的五个渲染结果，不是五个页面。
/// 所有状态迁移只改 <see cref="UiModel"/>，绘制统一走 <see cref="Render"/>，
/// 这样离屏渲染核对与真机行为完全一致。
/// </summary>
internal sealed class MainForm : Form
{
    private readonly Options _opt;
    private readonly DiskViewModel _disks = new();
    private readonly UiModel _m = new();
    private readonly FlashController _flash;

    private readonly DiskCard _card = new();
    private readonly EmptyNotice _empty = new();
    private readonly InfoLine _img = new();
    private readonly ProgressPanel _prog = new();
    private readonly Banner _okBanner = new(ok: true);
    private readonly Banner _errBanner = new(ok: false);
    private readonly PartitionTable _table = new();
    private readonly LogPanel _log = new();
    private readonly AckRow _ack = new();
    private readonly FlatButton _rescan = new("重新检测", FlatButtonKind.Ghost);
    private readonly FlatButton _go = new("开始刷写", FlatButtonKind.Primary);
    private readonly FlatButton _cancel = new("取消", FlatButtonKind.Ghost);

    private bool _suppressAckEvent;
    private bool _scanning;

    public MainForm(Options opt)
    {
        _opt = opt;
        Text = "EasyEFI 安装器 · " + PayloadInfo.Probe().FirmwareTag;
        BackColor = Theme.Bg;
        ForeColor = Theme.Fg;
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false;
        MinimizeBox = true;
        StartPosition = FormStartPosition.CenterScreen;
        AutoScaleMode = AutoScaleMode.None;         // 自己按 DeviceDpi 缩放（控件全部自绘）
        DoubleBuffered = true;
        ClientSize = new Size(Theme.Px(Theme.WinW) - 2 * Theme.Px(3), Theme.Px(420));

        _flash = new FlashController(Post);
        _flash.BytesProgress += OnBytes;
        _flash.StepDone += OnStep;
        _flash.LineLogged += line => _log.Append(Line(line));
        _flash.Finished += OnFinished;

        _card.SelectionChanged += v =>
        {
            _m.SelectDisk(v.Number);
            NoteUi("切换目标 → " + TargetTag() + "（勾选已重置）");
            Render();
        };
        _rescan.Click += (_, _) => Rescan();
        _go.Click += (_, _) => StartFlash();
        _cancel.Click += (_, _) => CancelFlash();
        _ack.CheckedChanged += v =>
        {
            if (_suppressAckEvent) return;
            _m.AckChecked = v;
            NoteUi(v ? "已勾选确认（目标：" + TargetTag() + "）" : "取消勾选");
            Render();
        };

        Controls.AddRange([_empty, _card, _img, _prog, _okBanner, _errBanner, _table, _log, _ack, _rescan, _go, _cancel]);

        Load += (_, _) =>
        {
            Theme.SetScale(DeviceDpi);
            RescaleAll();
            Rescan(initial: true);
        };
        FormClosing += (_, _) => _flash.Dispose();
    }

    private static string Line(string s) =>
        "[" + DateTime.Now.ToString("HH:mm:ss", CultureInfo.InvariantCulture) + "] " + s;

    /// <summary>只进面板的日志行（Core 的流水已经由 Core 自己落文件，这里不重复写）。</summary>
    private void AppendLine(string s) => _log.Append(Line(s));

    /// <summary>界面侧事件：面板 + 文件各一份。</summary>
    private void NoteUi(string s)
    {
        AppendLine(s);
        AppLog.Write(s);
    }

    private string TargetTag() => _m.Selected is { } v
        ? $"磁盘 {v.Number.ToString(CultureInfo.InvariantCulture)}（{v.Disk.FriendlyName}, {Formatters.Gib(v.Disk.Size)}）"
        : "（无目标盘）";

    // ================= 状态 → 界面（唯一渲染出口） =================

    private void Render()
    {
        bool showPick = _m.State != UiState.NoDisk;
        bool showProg = _m.State is UiState.Busy or UiState.Done or UiState.Failed;

        _empty.Visible = !showPick;
        _empty.Message = _m.ScanError is { Length: > 0 } err
            ? "扫描磁盘失败：" + err + "\n这不是「没插 U 盘」——点右下角「重新检测」可重试；提示需要管理员时请以管理员身份运行。"
            // 找到了盘但一块都不合格。绝不能报成"没有检测到可移动 U 盘"：那句话会把人推去
            // 反复拔插，而真实原因（系统盘 / 页面文件判不准 / 非 USB）本来就写在排除理由里。
            // 理由只上第一块盘 + 计数：整份清单已经在「详细日志」里，全铺到主面板会把
            // "极简单页"撑成一屏读不完的表格（实测 6 块盘 = 窗口 1114px 高）。
            : _m.Rejected.Count > 0
                ? $"检测到 {_m.Rejected.Count} 块物理盘，但没有一块符合写入条件。"
                  + $"\n第一个：{DiskViewModel.Summarize(_m.Rejected.Take(1))}"
                  + "\n逐盘原因见下方「详细日志」。"
                : "没有检测到可移动 U 盘。插入后点右下角「重新检测」。";
        _empty.Spinning = _scanning && _m.ScanError is null;

        _card.Visible = showPick;
        _card.SetContent(_m.Disks, _m.Selected, _m.State == UiState.Busy);

        _img.Visible = showPick;
        _img.Set(PayloadLine(), PayloadHash());

        _prog.Visible = showProg;

        bool isOk = _m.State == UiState.Done;
        bool isErr = _m.State == UiState.Failed;
        _okBanner.Visible = isOk;
        _errBanner.Visible = isErr;
        _table.Visible = isOk;
        if (isOk && _m.Outcome is { } o)
        {
            _okBanner.Set(FlashModel.DoneText(o.NtfsDetail), "", "");
            _table.Rows = o.Partitions;
        }
        if (isErr && _m.Outcome is { } f)
        {
            var (head, detail, remedy) = FlashModel.FailureText(f.FailClass, f.FailedStage, f.Failure);
            _errBanner.Set(head, detail, remedy);
            // 失败态也保留对照表：已经算出来的分区哈希正是判断"能不能引导"的依据
            _table.Visible = f.Partitions.Count > 0;
            if (_table.Visible) _table.Rows = f.Partitions;
        }

        _log.Visible = true;

        _suppressAckEvent = true;
        _ack.AckEnabled = _m.AckEnabled && !_scanning;
        _ack.Checked = _m.AckChecked;
        DiskInfo? ackTarget = (_m.Selected ?? _m.Disks.FirstOrDefault())?.Disk;
        (string p, string t, string s) = FlashModel.AckText(ackTarget);
        _ack.SetText(p, t, s);
        _suppressAckEvent = false;

        _prog.Value = _m.Progress;
        _rescan.Enabled = !_scanning && !_flash.IsRunning;
        _rescan.Visible = _m.State != UiState.Busy;
        _go.Visible = _m.State != UiState.Busy;
        _go.Enabled = _m.CanStart;
        _cancel.Visible = _m.State == UiState.Busy;
        _cancel.Enabled = _flash.IsRunning;
        _cancel.BusyIndicator = _flash.IsRunning;

        PerformBodyLayout();
    }

    private string PayloadLine()
    {
        PayloadInfo p = _m.Payload;
        string name = PayloadStore.DisplayName(_opt);
        if (!p.Embedded && _opt.ImagePath is null)
            return "内嵌固件：未内嵌 —— 这个 exe 打包时没有镜像资源，请用 --image=<路径> 指定镜像后重开";
        string size = p.ImageBytes is { } b ? Formatters.Human(b) : "?";
        string src = _opt.ImagePath is null ? "内嵌" : "外部文件";
        return $"内嵌固件：{name}  {size} · gzip {src}，运行时流式解压（不落地临时目录）";
    }

    private string PayloadHash() =>
        _m.Payload.Sha256 is { Length: > 0 } s ? "SHA-256 " + Formatters.Hash8(s) : "SHA-256 —";

    // ================= 手工布局（原型 .body 的 flex 列 + gap） =================

    private void PerformBodyLayout()
    {
        int padX = Theme.Px(Theme.BodyPadX);
        int w = ClientSize.Width - padX * 2;
        int gap = Theme.Px(Theme.Gap);
        int gapInner = Theme.Px(10);
        int y = Theme.Px(Theme.BodyPadTop);

        int Place(Control c, int h)
        {
            c.SetBounds(padX, y, w, h);
            y += h;
            return h;
        }

        // 高度由消息行数决定（Px(54) 只当下限）：写死高度会把"为什么你的盘不在列表里"的理由裁掉
        if (_empty.Visible) Place(_empty, Math.Max(Theme.Px(54), _empty.NaturalHeight(w)));
        else
        {
            Place(_card, _card.NaturalHeight(w));
            y += gapInner;
            Place(_img, Theme.Px(36));
        }

        if (_prog.Visible)
        {
            y += gapInner;
            Place(_prog, _prog.PreferredHeight(w));
        }

        if (_okBanner.Visible)
        {
            y += gapInner;
            Place(_okBanner, _okBanner.NaturalHeight(w));
            if (_table.Visible) { y += gapInner; Place(_table, _table.NaturalHeight()); }
        }
        if (_errBanner.Visible)
        {
            y += gapInner;
            Place(_errBanner, _errBanner.NaturalHeight(w));
            if (_table.Visible) { y += gapInner; Place(_table, _table.NaturalHeight()); }
        }

        y += gap;
        Place(_log, Theme.Px(_log.Expanded ? 30 + 150 : 30));

        y += gap;
        // 勾选文案是动态的（盘号/型号/容量），折行数会变 —— 底栏高度必须跟着算，不能钉死
        int ackW = w - Theme.Px(300);
        int ackH = Math.Max(Theme.Px(22), _ack.NaturalHeight(ackW));
        int footH = Math.Max(Math.Max(_go.WantSize.Height, _rescan.WantSize.Height), ackH);
        _ack.SetBounds(padX, y + (footH - ackH) / 2, ackW, ackH);

        int bx = ClientSize.Width - padX;
        // 右→左排：刷写中只有"取消"，其余状态是 [重新检测][开始刷写]
        FlatButton[] btns = _cancel.Visible ? new[] { _cancel } : new[] { _go, _rescan };
        foreach (FlatButton b in btns)
        {
            int bw = b.WantSize.Width;
            bx -= bw;
            b.SetBounds(bx, y + (footH - b.WantSize.Height) / 2, bw, b.WantSize.Height);
            bx -= Theme.Px(14);
        }

        int newH = y + footH + Theme.Px(Theme.BodyPadBottom);
        if (ClientSize.Height != newH) ClientSize = new Size(ClientSize.Width, newH);
    }

    protected override void OnDpiChanged(DpiChangedEventArgs e)
    {
        Theme.SetScale(e.DeviceDpiNew);
        RescaleAll();
        base.OnDpiChanged(e);
    }

    private void RescaleAll()
    {
        _rescan.Rescale();
        _go.Rescale();
        _cancel.Rescale();
        _ack.Rescale();
        _prog.Rescale();
        _table.Rescale();
        _log.Rescale();
        _empty.Rescale();
        _card.ApplyTheme();
        _okBanner.Rescale();
        _errBanner.Rescale();
        _img.Rescale();
        ClientSize = new Size(Theme.Px(Theme.WinW) - 2 * Theme.Px(3), ClientSize.Height);
        Render();
    }

    // ================= 扫描 =================

    private void Rescan(bool initial = false)
    {
        if (_scanning || _flash.IsRunning) return;
        _scanning = true;
        _m.ScanError = null;
        AppendLine((initial ? "启动扫描" : "重新检测") + $"（策略：{( _opt.AllowNonUsb ? "放宽非 USB" : "仅 USB")}）");
        if (_opt.AnyDevSwitch) AppendLine("开发开关生效：" + DescribeSwitches());

        Task.Run(() =>
        {
            _disks.Rescan(_opt.Policy);
            Post(() =>
            {
                _scanning = false;
                _m.Disks = _disks.Eligible;
                _m.Rejected = _disks.Rejected;
                _m.ScanError = _disks.ScanError;
                if (_disks.ScanError is not null) AppendLine("扫描失败: " + _disks.ScanError);
                else
                {
                    foreach (DiskView v in _disks.Eligible)
                        AppendLine($"候选 磁盘 {v.Number.ToString(CultureInfo.InvariantCulture)} '{v.Disk.FriendlyName}' SN={v.Disk.SerialNumber ?? "-"} " +
                                   $"{Formatters.Bytes(v.Disk.Size)} B bus={v.Disk.BusType} 布局={v.Disk.Style}");
                    if (_disks.Rejected.Count > 0)
                        AppendLine("已排除的盘：\n" + _disks.RejectSummary());
                }
                _m.GoIdleFromScan();
                if (_m.State == UiState.Ready && _m.Selected is { } sel)
                    AppendLine($"目标：磁盘 {sel.Number.ToString(CultureInfo.InvariantCulture)}（{sel.Disk.FriendlyName}, {Formatters.Gib(sel.Disk.Size)}, {sel.Disk.BusType}）");
                Render();
            });
        });
    }

    // ================= 刷写 =================

    private void StartFlash()
    {
        if (_m.Selected is not { } view || !_m.AckChecked) return;

        // 勾选之后再来一次二次确认（契约不变量 4：勾选 + 弹窗，两道门槛）
        string? warn = WarningFor(view);
        AppLog.Ui("请求刷写：" + TargetTag() + (warn is null ? "" : "；提示：" + warn));
        if (!ConfirmDialog.Confirm(this, view, warn))
        {
            AppendLine("已在二次确认里取消，什么都没做。");
            return;
        }

        PayloadInfo payload = PayloadInfo.Probe();
        _m.Payload = payload;

        FlashRequest req;
        try
        {
            if (_opt.TargetFile is not null)
            {
                // 开发自测路径：不碰任何物理盘
                AppendLine("开发开关 --target-file：" + _opt.TargetFile + "（不写物理盘）");
                req = new FlashRequest(-1, _opt.ImagePath, null);
            }
            else
            {
                IPayloadSource src = PayloadStore.Resolve(_opt);
                // 刷前按 SN + 容量重新核对（盘号会变，不能只记盘号）—— 与确认弹窗里显示的同一份事实
                req = new FlashRequest(
                    view.Number,
                    ImagePath: _opt.ImagePath,
                    Payload: _opt.ImagePath is null ? src : null,
                    ExpectedImageSha256: payload.Sha256,
                    ExpectedDiskSize: view.Disk.Size,
                    ExpectedSerial: string.IsNullOrWhiteSpace(view.Disk.SerialNumber) ? null : view.Disk.SerialNumber);
            }
        }
        catch (Exception ex)
        {
            AppendLine("无法开始：" + ex.Message);
            MessageBox.Show(this, ex.Message, "无法开始刷写", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }

        _m.State = UiState.Busy;
        _m.Outcome = null;
        _m.Progress = new ProgressInfo("正在准备…", "", 2, FillMode.Accent, FlashModel.NewStageStatuses());
        AppendLine("=== 开始刷写 " + TargetTag() + " ===");
        AppLog.Ui("确认通过，开始刷写 " + TargetTag());
        Render();

        try
        {
            _flash.Start(req, _opt.TargetFile, _opt.TargetFileSize);
        }
        catch (Exception ex)
        {
            _m.State = UiState.Failed;
            _m.Outcome = new FlashOutcome(false, ex.Message, [], [], "", 0, FailClass.Unknown, -1, null);
            AppendLine("启动后台任务失败: " + ex.Message);
            Render();
        }
    }

    private string? WarningFor(DiskView view)
    {
        var notes = new List<string>();
        if (!view.BusIsUsb) notes.Add("目标不是 USB 总线（" + view.Disk.BusType + "），由 --allow-non-usb 放宽而来");
        if (view.Disk.Style is PartitionStyle.MBR or PartitionStyle.Raw)
            notes.Add("现状是 " + view.Disk.Style + " 布局，分区表将被整盘换成 GPT");
        long image = _m.Payload.ImageBytes ?? 0;
        if (image > 0 && view.Disk.Size < image)
            notes.Add($"盘容量 {Formatters.Gib(view.Disk.Size)} 小于镜像 {Formatters.Human(image)}，会直接失败");
        if (_opt.TargetFile is not null) notes.Add("--target-file 生效：写入的是文件，不是物理盘");
        return notes.Count == 0 ? null : string.Join("；", notes);
    }

    private void CancelFlash()
    {
        AppendLine("正在取消（Core 不做自动回滚，盘会停在半刷状态）…");
        _flash.Cancel();
    }

    // ================= Core 回调（已在 UI 线程） =================

    private void OnBytes(long done, long total, double rate)
    {
        StageStatus[] st = _m.Progress.Stages;
        st[2] = StageStatus.Running;
        double pct = total > 0 ? 12.0 + 78.0 * done / total : 0;
        _m.Progress = new ProgressInfo("正在写入镜像…",
            $"{Formatters.Human(done)} / {Formatters.Human(total)} · {Formatters.Rate(rate)}",
            Math.Min(99, pct), FillMode.Accent, st);
        _prog.Value = _m.Progress;
    }

    private void OnStep(FlashStepInfo step)
    {
        StageStatus[] st = _m.Progress.Stages;
        FlashModel.Merge(st, step);
        string title = step.Status switch
        {
            StepStatus.Failed => "失败于「" + TitleOf(step) + "」",
            _ => "正在" + NextStageTitle(st) + "…",
        };
        _m.Progress = _m.Progress with { Stages = st, Title = title };
        AppendLine($"[步骤] {TitleOf(step)}（{step.Name}）→ {step.Status}" +
                   (step.Detail is { Length: > 0 } d ? " — " + d : ""));
        PerformBodyLayout();
    }

    private static string TitleOf(FlashStepInfo step)
    {
        int i = FlashModel.StageOf(step.Name);
        return i >= 0 ? FlashModel.StageTitles[i] : step.Name;
    }

    private static string NextStageTitle(StageStatus[] st)
    {
        for (int i = 0; i < st.Length; i++)
            if (st[i] == StageStatus.Running) return FlashModel.StageTitles[i];
        for (int i = 0; i < st.Length; i++)
            if (st[i] == StageStatus.Pending) return FlashModel.StageTitles[i];
        return "收尾";
    }

    private void OnLine(string line) => AppendLine(line);

    private void OnFinished(FlashOutcome o)
    {
        StageStatus[] st = FlashModel.NewStageStatuses();
        foreach (FlashStepInfo s in o.Steps) FlashModel.Merge(st, s);

        if (o.Ok)
        {
            for (int i = 0; i < st.Length; i++) st[i] = StageStatus.Ok;
            _m.State = UiState.Done;
            _m.Progress = new ProgressInfo("完成", Formatters.Human(_m.Payload.ImageBytes ?? o.DiskSize) +
                " / " + Formatters.Human(_m.Payload.ImageBytes ?? o.DiskSize), 100, FillMode.Done, st);
            AppendLine("=== 刷写完成 ===");
            foreach (PartitionResult p in o.Partitions)
                AppendLine($"  {p.Name}: 镜像 {p.ImageHash ?? "—"} 盘上 {p.DiskHash ?? "—"} {(p.Matched ? "一致" : "不符")}");
        }
        else
        {
            _m.State = UiState.Failed;
            int failed = o.FailedStage;
            string num = o.FailClass switch
            {
                FailClass.Untouched => "未写盘",
                FailClass.BootableNotGrown => "资料区扩容未完成",
                FailClass.HalfWritten => "半刷状态",
                _ => "未完成",
            };
            _m.Progress = _m.Progress with
            {
                Stages = st,
                Fill = FillMode.Fail,
                Title = failed >= 0 ? "失败于「" + FlashModel.StageTitles[failed] + "」" : "失败",
                Numbers = num,
            };
            AppendLine("=== 刷写失败：" + (o.Failure ?? "无原因") + " ===");
        }
        _m.Outcome = o;
        Render();
    }

    private string DescribeSwitches()
    {
        var l = new List<string>();
        if (_opt.AllowNonUsb) l.Add("--allow-non-usb");
        if (_opt.TargetFile is { } tf) l.Add("--target-file=" + tf);
        if (_opt.ImagePath is { } ip) l.Add("--image=" + ip);
        if (_opt.TargetFileSize > 0) l.Add("--target-size=" + Formatters.Bytes(_opt.TargetFileSize));
        return string.Join(" ", l);
    }

    private void Post(Action a)
    {
        if (!IsHandleCreated || IsDisposed) return;
        try { BeginInvoke(a); }
        catch (InvalidOperationException) { }   // ObjectDisposedException 也派生自它：窗体正在关闭，丢弃即可
    }

    /// <summary>离屏渲染核对用的注入入口（产品路径不调用：真状态来自扫描与 Core 回调）。</summary>
    internal UiModel Model => _m;

    internal void RenderForCheck() => Render();
}

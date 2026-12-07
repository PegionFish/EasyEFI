using System.Diagnostics;

namespace EasyEFI.App;

/// <summary>刷写过程的产出（已 marshal 回 UI 线程，控件层直接消费）。</summary>
internal sealed record FlashOutcome(
    bool Ok,
    string? Failure,
    IReadOnlyList<FlashStepInfo> Steps,
    IReadOnlyList<PartitionResult> Partitions,
    string ImageSha256,
    long DiskSize,
    FailClass FailClass,
    int FailedStage,
    string? NtfsDetail);

/// <summary>
/// 把 Core 的同步 Flasher.Run 放到后台线程跑，并把 IFlashObserver 的三个回调 marshal 回 UI 线程。
/// UI 线程在这期间只做重绘，不等任何 IO。
/// </summary>
internal sealed class FlashController
{
    private CancellationTokenSource? _cts;
    private Task<FlashOutcome>? _task;
    private readonly Action<Action> _postToUi;
    private readonly Stopwatch _clock = new();
    private long _lastBytes;
    private long _lastTicks;

    /// <param name="postToUi">把一段代码丢回 UI 线程执行（主窗用 BeginInvoke，绝不阻塞后台线程）。</param>
    public FlashController(Action<Action> postToUi) => _postToUi = postToUi;

    public bool IsRunning => _task is { IsCompleted: false };

    /// <summary>字节进度回调（done,total）——在 UI 线程上触发。</summary>
    public event Action<long, long, double>? BytesProgress;

    /// <summary>单步完成回调（step）——在 UI 线程上触发。</summary>
    public event Action<FlashStepInfo>? StepDone;

    /// <summary>日志行回调 —— 在 UI 线程上触发。</summary>
    public event Action<string>? LineLogged;

    /// <summary>结束回调 —— 在 UI 线程上触发。</summary>
    public event Action<FlashOutcome>? Finished;

    public void Start(FlashRequest req, string? fileTarget, long fileSize)
    {
        if (IsRunning) throw new InvalidOperationException("已经有一次刷写在跑");
        var cts = new CancellationTokenSource();
        _cts = cts;
        var steps = new List<FlashStepInfo>();
        var lockSteps = new object();
        _clock.Restart();
        _lastBytes = 0;
        _lastTicks = 0;

        IFlashObserver observer = new CallbackObserver(
            onStep: s => Post(() =>
            {
                var info = new FlashStepInfo(s.Name, s.Status, s.Detail);
                lock (lockSteps) steps.Add(info);
                StepDone?.Invoke(info);
            }),
            onBytes: (done, total) => Post(() =>
            {
                double rate = RateOf(done);
                BytesProgress?.Invoke(done, total, rate);
            }),
            onLog: line => Post(() => LineLogged?.Invoke(line)));

        _task = Task.Run(() =>
        {
            FlashReport report;
            try
            {
                if (fileTarget is not null)
                {
                    report = CoreBridge.RunToFile(req.ImagePath, fileTarget, fileSize, observer, cts.Token);
                }
                else report = Flasher.Run(req, observer, cts.Token);
            }
            catch (Exception ex)
            {
                // Flasher 的契约是"异常必须被 FlashReport 包住"；这里是 App 侧的最后一道保险
                report = new FlashReport(false, ex.GetType().Name + ": " + ex.Message, [], "", 0, []);
                Post(() => LineLogged?.Invoke("APP 捕获到未包裹的异常: " + ex.Message));
            }
            _clock.Stop();

            IReadOnlyList<FlashStepInfo> all;
            lock (lockSteps) all = [.. steps];
            var outcome = Summarize(report, all);
            Post(() => Finished?.Invoke(outcome));
            return outcome;
        }, cts.Token);
    }

    /// <summary>请求取消。Core 会保留半刷现场（契约：不自动回滚），UI 侧只负责转成失败态。</summary>
    public void Cancel()
    {
        AppLog.Ui("用户请求取消刷写");
        try { _cts?.Cancel(); }
        catch (ObjectDisposedException) { }
    }

    public void Dispose()
    {
        try { _cts?.Cancel(); } catch { }
        _cts?.Dispose();
    }

    private void Post(Action a)
    {
        try { _postToUi(a); }
        catch (ObjectDisposedException) { }      // 窗体已关：后台回调直接丢弃
        catch (InvalidOperationException) { }
        catch (Exception ex) { AppLog.Write("UI 回调投递失败: " + ex.Message); }
    }

    private double RateOf(long done)
    {
        long now = _clock.ElapsedTicks;
        if (done <= _lastBytes || _lastTicks == 0)
        {
            if (_lastTicks == 0) { _lastBytes = done; _lastTicks = now; }
            return done / Math.Max(0.001, _clock.Elapsed.TotalSeconds);
        }
        double dt = (now - _lastTicks) / Stopwatch.Frequency;
        double inst = dt > 0.05 ? (done - _lastBytes) / dt : 0;
        _lastBytes = done;
        _lastTicks = now;
        return inst > 0 ? inst : done / Math.Max(0.001, _clock.Elapsed.TotalSeconds);
    }

    private static FlashOutcome Summarize(FlashReport report, IReadOnlyList<FlashStepInfo> steps)
    {
        string? ntfs = null;
        foreach (FlashStepInfo s in steps)
            if (s.Name.Equals("ntfs.extend", StringComparison.OrdinalIgnoreCase)) { ntfs = s.Detail; break; }
        FailClass cls = report.Ok ? FailClass.Unknown : FlashModel.Classify(steps, report.Failure);
        int failed = FlashModel.FirstFailedStage(steps);
        return new FlashOutcome(report.Ok, report.Failure, steps, report.Partitions, report.ImageSha256, report.DiskSize, cls, failed, ntfs);
    }

    private sealed class CallbackObserver(Action<FlashStep> onStep, Action<long, long> onBytes, Action<string> onLog) : IFlashObserver
    {
        private readonly Action<FlashStep> _s = onStep;
        private readonly Action<long, long> _b = onBytes;
        private readonly Action<string> _l = onLog;

        // Core 保证这些回调来自后台线程，且不许向上抛（App 侧再包一层保险）
        public void OnStep(FlashStep step) { try { _s(step); } catch { } }
        public void OnBytesWritten(long done, long total) { try { _b(done, total); } catch { } }
        public void OnLog(string line) { try { _l(line); } catch { } }
    }
}

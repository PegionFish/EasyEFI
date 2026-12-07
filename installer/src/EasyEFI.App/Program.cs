namespace EasyEFI.App;

// 最小基线入口：证明 sln/csproj/manifest 三件套在本机能编出 exe。
// 真正的窗体、盘列表、危险确认、进度回调由 APP 单元替换本文件。
internal static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        ApplicationConfiguration.Initialize();

        if (args.Contains("--selftest"))
        {
            Console.Out.WriteLine("EasyEFI-Installer selftest: 基线入口就位（窗体与 Core 实现待 APP/CORE 单元接入）");
            return;
        }

        Application.Run(new Form
        {
            Text = "EasyEFI 安装器（骨架）",
            ClientSize = new Size(560, 220),
            StartPosition = FormStartPosition.CenterScreen,
            Controls = { new Label
            {
                AutoSize = false,
                Dock = DockStyle.Fill,
                Text = "工程骨架已就位。\n窗体、目标盘选择、刷写流程由 APP 单元实现。",
                TextAlign = ContentAlignment.MiddleCenter
            } }
        });
    }
}

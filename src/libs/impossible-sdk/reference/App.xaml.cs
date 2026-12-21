using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices.WindowsRuntime;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Markup;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Animation;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.UI;
using Windows.UI.ViewManagement;

namespace Reference;

[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
public sealed class CaseFileSpec
{
    [JsonPropertyName("cases")] public List<CaseSpec> Cases { get; set; } = new();
}

[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
public sealed class FrameSpec
{
    [JsonPropertyName("width")] public int Width { get; set; } = 160;
    [JsonPropertyName("height")] public int Height { get; set; } = 64;
    [JsonPropertyName("background")] public string? Background { get; set; }
}

[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
public sealed class CaseSpec
{
    [JsonPropertyName("id")] public string Id { get; set; } = "";
    [JsonPropertyName("case_group")] public string? CaseGroup { get; set; }
    [JsonPropertyName("control")] public string Control { get; set; } = "";
    [JsonPropertyName("style")] public string? Style { get; set; }
    [JsonPropertyName("theme")] public string? Theme { get; set; }
    [JsonPropertyName("scale")] public double Scale { get; set; } = 1.0;
    [JsonPropertyName("flow_direction")] public string? FlowDirection { get; set; }
    [JsonPropertyName("state")] public string? State { get; set; }
    [JsonPropertyName("use_transitions")] public bool UseTransitions { get; set; }
    [JsonPropertyName("storyboard_timeout_ms")] public int StoryboardTimeoutMs { get; set; } = 3000;
    [JsonPropertyName("frame")] public FrameSpec Frame { get; set; } = new();
    [JsonPropertyName("properties")] public Dictionary<string, JsonElement>? Properties { get; set; }
    [JsonPropertyName("items")] public List<string>? Items { get; set; }
    [JsonPropertyName("children")] public List<CaseSpec>? Children { get; set; }
    [JsonPropertyName("script")] public List<ScriptActionSpec>? Script { get; set; }
    [JsonPropertyName("dump_tree")] public bool DumpTree { get; set; } = true;
    [JsonPropertyName("probe_box")] public int[]? ProbeBox { get; set; }
    [JsonPropertyName("probe_radii")] public double[]? ProbeRadii { get; set; }
    [JsonPropertyName("template_xaml")] public string? TemplateXaml { get; set; }
    [JsonPropertyName("rich_text_rtf")] public string? RichTextRtf { get; set; }
    [JsonPropertyName("layout_at_scale")] public bool LayoutAtScale { get; set; }
    [JsonPropertyName("dump_text_lines")] public bool DumpTextLines { get; set; }
    [JsonPropertyName("nav_file")] public string? NavFile { get; set; }
    [JsonPropertyName("para_file")] public string? ParaFile { get; set; }
    [JsonPropertyName("font_family")] public string? FontFamily { get; set; }
}

public partial class App : Application
{
    private Window? window;

    public App() => InitializeComponent();

    protected override async void OnLaunched(LaunchActivatedEventArgs args)
    {
        var cli = Environment.GetCommandLineArgs();
        if (cli.Length >= 3 && cli[1] == "--dump-cmap")
        {
            List<int[]>? acc = null;
            for (int i = 2; i < cli.Length; i++)
            {
                var r = ReadFontCmapRanges(cli[i]);
                acc = acc == null ? r : IntersectRanges(acc, r);
            }
            Console.WriteLine(JsonSerializer.Serialize(acc ?? new List<int[]>()));
            Environment.Exit(0);
            return;
        }
        if (cli.Length >= 3 && cli[1] == "--dump-font-info")
        {
            var faces = new List<object>();
            for (int i = 2; i < cli.Length; i++)
            {
                foreach (var (fams, rngs) in ReadFontFileFaces(cli[i]))
                {
                    faces.Add(new { families = fams, ranges = rngs });
                }
            }
            Console.WriteLine(JsonSerializer.Serialize(faces));
            Environment.Exit(0);
            return;
        }
        if (cli.Length >= 2 && cli[1] == "--check-storyboard-budget")
        {
            var (wEq, sEq) = PlanGeneratedTransitionWait("eq", "Pressed", 100, 0, 100);
            if (wEq + sEq > 100 || sEq != 0)
            {
                throw new InvalidOperationException($"equality budget violated: wait={wEq} settle={sEq}");
            }
            var (wOk, sOk) = PlanGeneratedTransitionWait("ok", "Pressed", 60, 0, 100);
            if (wOk != 60 || sOk != 40)
            {
                throw new InvalidOperationException($"headroom budget violated: wait={wOk} settle={sOk}");
            }
            bool threwOver = false;
            try { PlanGeneratedTransitionWait("over", "Pressed", 100, 0, 99); }
            catch (InvalidOperationException) { threwOver = true; }
            if (!threwOver) throw new InvalidOperationException("expected genMs > timeoutMs refusal");
            bool threwElapsed = false;
            try { PlanGeneratedTransitionWait("elapsed", "Pressed", 100, 101, 100); }
            catch (InvalidOperationException) { threwElapsed = true; }
            if (!threwElapsed) throw new InvalidOperationException("expected elapsedMs > timeoutMs refusal");
            Console.WriteLine("storyboard-budget-ok");
            Environment.Exit(0);
            return;
        }
        // A capture takes the foreground, the mouse and the keyboard, so it opens a window only where that was asked for:
        // "vm" in the test machine (tools/winvm/live.py), "desktop" by the person at this one.
        // "vm" counts only where Hyper-V says this is a guest, so it can never stand for the owner's word.
        string? display = Environment.GetEnvironmentVariable("IMPOSSIBLE_DISPLAY");
        using var guest = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Virtual Machine\Guest\Parameters");
        if (display != "desktop" && !(display == "vm" && guest?.GetValue("VirtualMachineName") != null))
        {
            Console.Error.WriteLine("Reference.exe would take the mouse and keyboard: run python3 tools/winvm/live.py, or set IMPOSSIBLE_DISPLAY=desktop yourself to use this desktop");
            Environment.Exit(77);
            return;
        }
        string folder = cli.Length > 1 ? cli[1] : throw new InvalidOperationException("Usage: Reference.exe <out_dir> [--cases <path>]");
        string? casesPath = null;
        bool nativeClipProbe = false;
        bool contrastFourProbe = false;
        for (int i = 2; i < cli.Length; i++)
        {
            if (cli[i] == "--cases" && i + 1 < cli.Length)
            {
                casesPath = cli[++i];
            }
            else if (cli[i] == "--native-clipboard-probe")
            {
                nativeClipProbe = true;
            }
            else if (cli[i] == "--contrast-four-controls")
            {
                contrastFourProbe = true;
            }
        }

        try
        {
            Directory.CreateDirectory(folder);
            var canvas = new Grid();
            window = new Window { Content = canvas, Title = "Impossible UI reference" };
            PlaceWindowOnTargetMonitor(window, 900, 700);
            window.Activate();
            await Task.Delay(800);
            if (nativeClipProbe)
            {
                await RunNativeClipboardProbeAsync(canvas, folder);
            }
            else if (contrastFourProbe)
            {
                await RunContrastFourControlsProbeAsync(window, canvas, folder, casesPath);
            }
            else
            {
                await RunCases(window, canvas, folder, casesPath);
            }
            Environment.Exit(0);
        }
        catch (Exception error)
        {
            File.WriteAllText(Path.Combine(folder, "error.txt"), error.ToString());
            Environment.Exit(1);
        }
    }

    private static async Task RunNativeClipboardProbeAsync(Grid canvas, string folder)
    {
        var panel = new StackPanel { Orientation = Orientation.Vertical, Spacing = 8, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        var tb = new TextBox { Width = 200, Height = 32 };
        var seed = new TextBox { Width = 200, Height = 64, AcceptsReturn = true };
        panel.Children.Add(tb);
        panel.Children.Add(seed);
        canvas.Children.Add(panel);
        await Task.Delay(150);

        var steps = new List<Dictionary<string, object?>>();
        void Snap(string name)
        {
            steps.Add(new Dictionary<string, object?>
            {
                ["step"] = name,
                ["text"] = tb.Text,
                ["sel_start"] = tb.SelectionStart,
                ["sel_len"] = tb.SelectionLength,
            });
        }
        async Task SeedClipboardViaTextBox(string text)
        {
            seed.Focus(FocusState.Programmatic);
            await Task.Delay(40);
            seed.Text = text;
            await Task.Delay(40);
            seed.SelectAll();
            await Task.Delay(40);
            seed.CopySelectionToClipboard();
            await Task.Delay(60);
            tb.Focus(FocusState.Programmatic);
            await Task.Delay(40);
        }

        // 0. Empty real Windows clipboard paste: atomic no-op preserving selection and text.
        tb.Focus(FocusState.Programmatic);
        await Task.Delay(60);
        tb.Text = "Keep";
        await Task.Delay(60);
        tb.SelectAll();
        await Task.Delay(60);
        tb.PasteFromClipboard();
        await Task.Delay(80);
        Snap("empty_clipboard_paste");

        // 1. Hello: SelectAll -> Cut -> Paste -> Undo -> Redo via real WinUI 3 TextBox native clipboard.
        tb.Text = "Hello";
        await Task.Delay(60);
        tb.SelectAll();
        await Task.Delay(60);
        Snap("hello_sel_all");
        tb.CutSelectionToClipboard();
        await Task.Delay(80);
        Snap("hello_cut");
        tb.PasteFromClipboard();
        await Task.Delay(80);
        Snap("hello_paste");
        tb.Undo();
        await Task.Delay(80);
        Snap("hello_undo");
        tb.Redo();
        await Task.Delay(80);
        Snap("hello_redo");

        // 2. Single-line CRLF truncation: "Line1\r\nLine2" -> "Line1".
        tb.Text = "";
        await SeedClipboardViaTextBox("Line1\r\nLine2");
        tb.PasteFromClipboard();
        await Task.Delay(80);
        Snap("crlf_single_line_paste");

        // 3. Non-BMP supplementary UTF-16 surrogate pair: "A\U0001F600B" (4 UTF-16 code units).
        tb.Text = "";
        await SeedClipboardViaTextBox("A\U0001F600B");
        tb.PasteFromClipboard();
        await Task.Delay(80);
        tb.SelectAll();
        await Task.Delay(60);
        Snap("nonbmp_paste_sel_all");

        // 4. MaxLength=4 clamping on paste of "123456" -> "1234".
        tb.MaxLength = 4;
        tb.Text = "";
        await SeedClipboardViaTextBox("123456");
        tb.PasteFromClipboard();
        await Task.Delay(80);
        Snap("maxlength_4_paste");
        tb.MaxLength = 0;

        string json = JsonSerializer.Serialize(new Dictionary<string, object?> { ["steps"] = steps });
        File.WriteAllText(Path.Combine(folder, "native_clipboard.json"), json);
    }

    // CaptionTextBlockStyle sets XamlAutoFontFamily locally, overriding the
    // font requested by the case. Apply the fixture font to both label parts.
    private static void ApplyCaptionFont(DependencyObject root, FontFamily family)
    {
        if (root is TextBlock { Name: "PART_TitleText" or "PART_SubtitleText" } label)
            label.FontFamily = family;
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(root); ++i)
            ApplyCaptionFont(VisualTreeHelper.GetChild(root, i), family);
    }

    private static async Task RunContrastFourControlsProbeAsync(Window window, Grid canvas, string folder, string? casesPath)
    {
        const uint SPI_GETHIGHCONTRAST = 0x0042;
        const uint SPI_SETHIGHCONTRAST = 0x0043;
        const uint HCF_HIGHCONTRASTON = 0x00000001;
        const uint HCF_AVAILABLE = 0x00000002;
        const uint SPIF_SENDCHANGE = 0x0002;

        var origHc = new HIGHCONTRASTW { cbSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf<HIGHCONTRASTW>() };
        if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, origHc.cbSize, ref origHc, 0))
        {
            throw new InvalidOperationException("SPI_GETHIGHCONTRAST failed");
        }
        bool initialContrast = (origHc.dwFlags & HCF_HIGHCONTRASTON) != 0;
        uint initialWindow = GetSysColor(5), initialText = GetSysColor(8);
        // Change the same visible title bar throughout the probe. Only the
        // existing contrast transaction changes a system preference.
        var title = new TitleBar { Title = "Calculator", Width = 480, FontFamily = new FontFamily("Selawik") };
        var frame = new Grid { Width = 480, Height = 32 };
        frame.Children.Add(title);
        canvas.Children.Add(frame);
        async Task SaveTitle(string name, ElementTheme theme, Color ground)
        {
            frame.RequestedTheme = theme;
            frame.Background = new SolidColorBrush(ground);
            await Task.Delay(180);
            ApplyCaptionFont(title, title.FontFamily);
            var (pixels, width, height) = await CaptureSettledAsync(frame, name);
            if (width != 480 || height != 32) throw new InvalidOperationException($"Unexpected {name} size");
            File.WriteAllBytes(Path.Combine(folder, name + ".bgra"), pixels);
        }
        var light = Color.FromArgb(255, 243, 243, 243);
        await SaveTitle("active", ElementTheme.Light, light);
        var other = new Window { Content = new Grid() };
        try
        {
            other.Activate();
            if (GetForegroundWindow() != WinRT.Interop.WindowNative.GetWindowHandle(other))
                throw new InvalidOperationException("Caption did not deactivate");
            await SaveTitle("inactive", ElementTheme.Light, light);
        }
        finally
        {
            other.Close();
            window.Activate();
        }
        await SaveTitle("reactivated", ElementTheme.Light, light);
        var accent = new UISettings().GetColorValue(UIColorType.AccentDark1);
        await CheckCaptionAccent(window, title, name => SaveTitle(name, ElementTheme.Light, light));
        await SaveTitle("dark", ElementTheme.Dark, Color.FromArgb(255, 32, 32, 32));
        var results = new Dictionary<string, object?>();
        bool restored = false;
        try
        {
            var hcOn = new HIGHCONTRASTW
            {
                cbSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf<HIGHCONTRASTW>(),
                dwFlags = HCF_HIGHCONTRASTON | HCF_AVAILABLE,
                lpszDefaultScheme = IntPtr.Zero,
            };
            bool enabledOk = SystemParametersInfoW(SPI_SETHIGHCONTRAST, hcOn.cbSize, ref hcOn, SPIF_SENDCHANGE);
            await Task.Delay(350);
            results["caption_accent"] = $"{accent.A:X2}{accent.R:X2}{accent.G:X2}{accent.B:X2}";
            results["spi_enabled"] = enabledOk;
            // SPI reports success before the new palette reaches the window.
            for (int n = 0; n < 40 && !new AccessibilitySettings().HighContrast; ++n) await Task.Delay(50);
            await Task.Delay(650);
            results["window_sys_color"] = GetSysColor(5);
            results["text_sys_color"] = GetSysColor(8);
            results["button_face"] = GetSysColor(15);
            results["button_text"] = GetSysColor(18);
            results["highlight"] = GetSysColor(13);
            results["highlight_text"] = GetSysColor(14);
            results["gray_text"] = GetSysColor(17);

            var items = new (string id, FrameworkElement el, int w, int h)[]
            {
                ("hc-btn", new Button { Width = 120, Height = 32, Content = "Press", HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }, 160, 64),
                ("hc-ts", new ToggleSwitch { IsOn = true, MinWidth = 40, Width = 40, OnContent = "", OffContent = "", HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }, 160, 64),
                ("hc-tb", new TextBox { Width = 200, Height = 32, PlaceholderText = "Type here", HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }, 240, 64),
                ("hc-lv", new ListView { Width = 200, Height = 160, ItemsSource = new[] { "Item 0", "Item 1", "Item 2" }, SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }, 240, 200),
            };
            var captures = new Dictionary<string, object?>();
            foreach (var (cid, el, w, h) in items)
            {
                canvas.Children.Clear();
                var box = new Grid { Width = w, Height = h, Background = new SolidColorBrush(Colors.Black) };
                box.Children.Add(el);
                canvas.Children.Add(box);
                await Task.Delay(180);
                var rtb = new RenderTargetBitmap();
                await rtb.RenderAsync(box, w, h);
                var buf = await rtb.GetPixelsAsync();
                byte[] bytes = buf.ToArray();
                string fname = $"{cid}.bgra";
                File.WriteAllBytes(Path.Combine(folder, fname), bytes);
                captures[cid] = new Dictionary<string, object?> { ["file"] = fname, ["w"] = rtb.PixelWidth, ["h"] = rtb.PixelHeight, ["bytes"] = bytes.Length };
            }
            var active = new HIGHCONTRASTW { cbSize = origHc.cbSize };
            if (!enabledOk || !SystemParametersInfoW(SPI_GETHIGHCONTRAST, active.cbSize, ref active, 0) ||
                (active.dwFlags & HCF_HIGHCONTRASTON) == 0)
                throw new InvalidOperationException("TitleBar requires active high contrast");
            uint rgb = GetSysColor(5);
            var background = Color.FromArgb(255, (byte)rgb, (byte)(rgb >> 8), (byte)(rgb >> 16));
            canvas.Children.Clear();
            canvas.Children.Add(frame);
            await SaveTitle("contrast", ElementTheme.Default, background);
            foreach (int pct in new[] { 100, 150, 200, 300 })
            {
                canvas.Children.Clear();
                var bar = new TitleBar { Title = "Calculator", Subtitle = "Standard", Width = 480,
                                         FontFamily = new FontFamily("Selawik") };
                var box = new Grid { Width = 480, Height = 32, Background = new SolidColorBrush(background) };
                box.Children.Add(bar);
                canvas.Children.Add(box);
                await Task.Delay(180);
                var rtb = new RenderTargetBitmap();
                ApplyCaptionFont(bar, bar.FontFamily);
                await rtb.RenderAsync(box, 480 * pct / 100, 32 * pct / 100);
                string id = $"hc-caption-{pct}";
                File.WriteAllBytes(Path.Combine(folder, id + ".bgra"), (await rtb.GetPixelsAsync()).ToArray());
                captures[id] = new { file = id + ".bgra", w = rtb.PixelWidth, h = rtb.PixelHeight };
            }
            if (casesPath != null)
                await RunCases(window, canvas, folder, casesPath, background);
            results["captures"] = captures;
        }
        finally
        {
            origHc.cbSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf<HIGHCONTRASTW>();
            restored = SystemParametersInfoW(SPI_SETHIGHCONTRAST, origHc.cbSize, ref origHc, SPIF_SENDCHANGE);
            canvas.Children.Clear();
            canvas.Children.Add(frame);
            window.Activate();
            // SPI can return while the window is still using the outgoing theme.
            // Wait for the system change and foreground activation before sampling the title.
            bool Ready() => new AccessibilitySettings().HighContrast == initialContrast &&
                GetSysColor(5) == initialWindow && GetSysColor(8) == initialText &&
                GetForegroundWindow() == WinRT.Interop.WindowNative.GetWindowHandle(window);
            for (int n = 0; n < 100 && !Ready(); ++n) await Task.Delay(50);
            if (!restored || !Ready()) throw new InvalidOperationException("Caption contrast or activation did not restore");
            results["restored"] = restored;
            await SaveTitle("restored", ElementTheme.Light, light);
            results["initial_contrast"] = initialContrast;
            results["restored_contrast"] = new AccessibilitySettings().HighContrast;
            results["restored_active"] = GetForegroundWindow() == WinRT.Interop.WindowNative.GetWindowHandle(window);
            File.WriteAllText(Path.Combine(folder, "contrast_four.json"), JsonSerializer.Serialize(results));
        }
    }

    [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
    private struct WinPoint { public int X; public int Y; }

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern IntPtr MonitorFromPoint(WinPoint pt, uint dwFlags);

    [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    private struct HIGHCONTRASTW
    {
        public uint cbSize;
        public uint dwFlags;
        public IntPtr lpszDefaultScheme;
    }

    [System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    private static extern bool SystemParametersInfoW(uint uiAction, uint uiParam, ref HIGHCONTRASTW pvParam, uint fWinIni);

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern uint GetSysColor(int nIndex);

    [System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetSysColors(int cElements, int[] lpaElements, uint[] lpaRgbValues);

    [System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    private static extern IntPtr SendMessageTimeoutW(IntPtr hWnd, uint Msg, IntPtr wParam, string? lParam, uint fuFlags, uint uTimeout, out IntPtr lpdwResult);

    [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
    private struct IMMERSIVE_COLOR_PREFERENCE
    {
        public uint crStartColor;
        public uint crAccentColor;
    }

    [System.Runtime.InteropServices.DllImport("uxtheme.dll", EntryPoint = "#120")]
    private static extern int GetUserColorPreference(out IMMERSIVE_COLOR_PREFERENCE pcpPreference, bool fForceReload);

    [System.Runtime.InteropServices.DllImport("uxtheme.dll", EntryPoint = "#122")]
    private static extern int SetUserColorPreference(ref IMMERSIVE_COLOR_PREFERENCE pcpPreference, bool fForceCommit);

    [System.Runtime.InteropServices.DllImport("advapi32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    private static extern int RegGetValueW(IntPtr hkey, string lpSubKey, string lpValue, uint dwFlags, out uint pdwType, byte[] pvData, ref uint pcbData);

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern bool ClientToScreen(IntPtr hWnd, ref WinPoint lpPoint);

    [System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true)]
    private static extern bool InitializeTouchInjection(uint maxCount, uint dwMode);

    [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
    private struct WIN_RECT { public int Left, Top, Right, Bottom; }

    [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
    private struct POINTER_INFO
    {
        public uint pointerType;
        public uint pointerId;
        public uint frameId;
        public uint pointerFlags;
        public IntPtr sourceDevice;
        public IntPtr hwndTarget;
        public WinPoint ptPixelLocation;
        public WinPoint ptHimetricLocation;
        public WinPoint ptPixelLocationRaw;
        public WinPoint ptHimetricLocationRaw;
        public uint dwTime;
        public uint historyCount;
        public int InputData;
        public uint dwKeyStates;
        public ulong PerformanceCount;
        public int ButtonChangeType;
    }

    [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
    private struct POINTER_TOUCH_INFO
    {
        public POINTER_INFO pointerInfo;
        public uint touchFlags;
        public uint touchMask;
        public WIN_RECT rcContact;
        public WIN_RECT rcContactRaw;
        public uint orientation;
        public uint pressure;
    }

    [System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true)]
    private static extern bool InjectTouchInput(uint count, POINTER_TOUCH_INFO[] contacts);

    [System.Runtime.InteropServices.DllImport("shcore.dll")]
    private static extern int GetDpiForMonitor(IntPtr hmonitor, int dpiType, out uint dpiX, out uint dpiY);

    private static uint GetDisplayAreaDpi(Microsoft.UI.Windowing.DisplayArea area)
    {
        var wa = area.WorkArea;
        var pt = new WinPoint { X = wa.X + Math.Max(1, wa.Width / 2), Y = wa.Y + Math.Max(1, wa.Height / 2) };
        IntPtr hmon = MonitorFromPoint(pt, 2 /* MONITOR_DEFAULTTONEAREST */);
        if (hmon != IntPtr.Zero && GetDpiForMonitor(hmon, 0 /* MDT_EFFECTIVE_DPI */, out uint dpiX, out _) == 0 && dpiX > 0)
        {
            return dpiX;
        }
        return 96;
    }

    private static void PlaceWindowOnTargetMonitor(Window win, int width, int height)
    {
        var areas = Microsoft.UI.Windowing.DisplayArea.FindAll();
        Microsoft.UI.Windowing.DisplayArea? chosen = null;
        string? envMon = Environment.GetEnvironmentVariable("IMPOSSIBLE_REFERENCE_MONITOR")?.Trim();
        if (!string.IsNullOrEmpty(envMon))
        {
            if (envMon.Equals("primary", StringComparison.OrdinalIgnoreCase))
            {
                chosen = Microsoft.UI.Windowing.DisplayArea.Primary;
            }
            else if (int.TryParse(envMon, NumberStyles.Integer, CultureInfo.InvariantCulture, out int idx) && idx >= 1 && idx <= areas.Count)
            {
                chosen = areas[idx - 1];
            }
            else
            {
                throw new InvalidOperationException($"IMPOSSIBLE_REFERENCE_MONITOR='{envMon}' is invalid (expected 'primary' or 1..{areas.Count})");
            }
        }
        else if (areas.Count > 1)
        {
            // Default to the first non-primary 100%-DPI (96 DPI) monitor so multi-scale captures stay valid and off the primary screen.
            for (int i = 0; i < areas.Count; i++)
            {
                if (!areas[i].IsPrimary && GetDisplayAreaDpi(areas[i]) == 96)
                {
                    chosen = areas[i];
                    break;
                }
            }
        }
        if (chosen != null)
        {
            var wa = chosen.WorkArea;
            int x = wa.X + Math.Max(0, (wa.Width - width) / 2);
            int y = wa.Y + Math.Max(0, (wa.Height - height) / 2);
            win.AppWindow.MoveAndResize(new Windows.Graphics.RectInt32(x, y, width, height));
        }
        else
        {
            win.AppWindow.Resize(new Windows.Graphics.SizeInt32(width, height));
        }
    }

    private static void CheckNoCaseCollidingKeys(JsonElement elem, string path)
    {
        if (elem.ValueKind == JsonValueKind.Object)
        {
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var prop in elem.EnumerateObject())
            {
                if (!seen.Add(prop.Name))
                {
                    throw new InvalidOperationException($"{path}: duplicate case-colliding JSON key '{prop.Name}'");
                }
                CheckNoCaseCollidingKeys(prop.Value, $"{path}.{prop.Name}");
            }
        }
        else if (elem.ValueKind == JsonValueKind.Array)
        {
            int idx = 0;
            foreach (var item in elem.EnumerateArray())
            {
                CheckNoCaseCollidingKeys(item, $"{path}[{idx++}]");
            }
        }
    }

    private static List<CaseSpec> LoadCases(string? casesPath)
    {
        var opts = new JsonSerializerOptions { PropertyNameCaseInsensitive = true };
        var files = new List<string>();
        if (!string.IsNullOrEmpty(casesPath))
        {
            if (Directory.Exists(casesPath))
            {
                files.AddRange(Directory.GetFiles(casesPath, "*.json").OrderBy(p => p, StringComparer.Ordinal));
            }
            else if (File.Exists(casesPath))
            {
                files.Add(casesPath);
            }
            else
            {
                throw new InvalidOperationException($"cases path not found: {casesPath}");
            }
        }
        else
        {
            string defaultDir = Path.Combine(AppContext.BaseDirectory, "cases");
            if (!Directory.Exists(defaultDir))
            {
                defaultDir = Path.Combine(Directory.GetCurrentDirectory(), "reference", "cases");
            }
            if (!Directory.Exists(defaultDir))
            {
                throw new InvalidOperationException($"default cases directory not found: {defaultDir}");
            }
            files.AddRange(Directory.GetFiles(defaultDir, "*.json").OrderBy(p => p, StringComparer.Ordinal));
        }

        var all = new List<CaseSpec>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var validId = new Regex(@"^[A-Za-z0-9][A-Za-z0-9._-]*$", RegexOptions.CultureInvariant);
        foreach (var file in files)
        {
            string rawJson = File.ReadAllText(file);
            using (var doc = JsonDocument.Parse(rawJson))
            {
                CheckNoCaseCollidingKeys(doc.RootElement, file);
            }
            var spec = JsonSerializer.Deserialize<CaseFileSpec>(rawJson, opts)
                       ?? throw new InvalidOperationException($"{file}: invalid JSON");
            foreach (var c in spec.Cases)
            {
                if (string.IsNullOrWhiteSpace(c.Id) || !validId.IsMatch(c.Id) || c.Id.Contains("..", StringComparison.Ordinal))
                {
                    throw new InvalidOperationException($"{file}: invalid case id '{c.Id}' (must match [A-Za-z0-9][A-Za-z0-9._-]* without '..')");
                }
                if (!seen.Add(c.Id))
                {
                    throw new InvalidOperationException($"{file}: duplicate case id '{c.Id}' (case-insensitive)");
                }
                all.Add(c);
            }
        }
        return all;
    }

    private static Color ParseColor(string caseId, string field, string raw)
    {
        string s = raw.Trim();
        if (s.StartsWith("#")) s = s[1..];
        if (s.Length == 6) s = "FF" + s;
        if (s.Length != 8 || !uint.TryParse(s, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out uint v))
        {
            throw new InvalidOperationException($"{caseId}.{field}: invalid color '{raw}'");
        }
        return Color.FromArgb((byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v);
    }

    private static Thickness ParseThickness(string caseId, string field, JsonElement val)
    {
        if (val.ValueKind == JsonValueKind.Number)
        {
            double d = val.GetDouble();
            return new Thickness(d);
        }
        if (val.ValueKind == JsonValueKind.Array)
        {
            var arr = val.EnumerateArray().Select(e => e.GetDouble()).ToArray();
            return arr.Length switch
            {
                1 => new Thickness(arr[0]),
                2 => new Thickness(arr[0], arr[1], arr[0], arr[1]),
                4 => new Thickness(arr[0], arr[1], arr[2], arr[3]),
                _ => throw new InvalidOperationException($"{caseId}.{field}: expected 1, 2, or 4 numbers for Thickness"),
            };
        }
        throw new InvalidOperationException($"{caseId}.{field}: invalid Thickness value");
    }

    private static CornerRadius ParseCornerRadius(string caseId, string field, JsonElement val)
    {
        if (val.ValueKind == JsonValueKind.Number)
        {
            double d = val.GetDouble();
            return new CornerRadius(d);
        }
        if (val.ValueKind == JsonValueKind.Array)
        {
            var arr = val.EnumerateArray().Select(e => e.GetDouble()).ToArray();
            return arr.Length switch
            {
                1 => new CornerRadius(arr[0]),
                4 => new CornerRadius(arr[0], arr[1], arr[2], arr[3]),
                _ => throw new InvalidOperationException($"{caseId}.{field}: expected 1 or 4 numbers for CornerRadius"),
            };
        }
        throw new InvalidOperationException($"{caseId}.{field}: invalid CornerRadius value");
    }

    private static TEnum ParseEnum<TEnum>(string caseId, string field, string raw) where TEnum : struct
    {
        if (!Enum.TryParse<TEnum>(raw, ignoreCase: false, out var result))
        {
            throw new InvalidOperationException($"{caseId}.{field}: invalid {typeof(TEnum).Name} '{raw}'");
        }
        return result;
    }

    private static FrameworkElement InstantiateControl(string caseId, string controlName)
    {
        if (string.IsNullOrWhiteSpace(controlName))
        {
            throw new InvalidOperationException($"{caseId}.control: missing control type");
        }
        Type? type = typeof(Button).Assembly.GetType($"Microsoft.UI.Xaml.Controls.{controlName}", throwOnError: false, ignoreCase: false)
            ?? typeof(Button).Assembly.GetType($"Microsoft.UI.Xaml.Controls.Primitives.{controlName}", throwOnError: false, ignoreCase: false)
            ?? typeof(Button).Assembly.GetType($"Microsoft.UI.Xaml.Shapes.{controlName}", throwOnError: false, ignoreCase: false);
        if (type != null && typeof(FrameworkElement).IsAssignableFrom(type) && !type.IsAbstract)
        {
            var ctor = type.GetConstructor(Type.EmptyTypes);
            if (ctor != null)
            {
                return (FrameworkElement)ctor.Invoke(null);
            }
        }
        throw new InvalidOperationException($"{caseId}.control: unknown control type '{controlName}'");
    }

    private static FrameworkElement CreateElement(CaseSpec spec, double scaleFactor, List<(CaseSpec Spec, FrameworkElement Element)>? pendingStates = null, bool isChild = false)
    {
        string caseId = spec.Id;
        if (isChild)
        {
            if (spec.Script != null && spec.Script.Count > 0)
                throw new InvalidOperationException($"{caseId}: child element cannot specify 'script'");
            if (spec.ProbeBox != null || spec.ProbeRadii != null)
                throw new InvalidOperationException($"{caseId}: child element cannot specify probe_box/probe_radii");
            if (Math.Abs(spec.Scale - 1.0) > 1e-6)
                throw new InvalidOperationException($"{caseId}: child element cannot override 'scale'");
            if (!string.IsNullOrEmpty(spec.CaseGroup))
                throw new InvalidOperationException($"{caseId}: child element cannot specify 'case_group'");
        }
        FrameworkElement el = InstantiateControl(caseId, spec.Control);
        if (!string.IsNullOrEmpty(spec.State))
        {
            pendingStates?.Add((spec, el));
        }

        if (!string.IsNullOrEmpty(spec.Style))
        {
            if (!Current.Resources.TryGetValue(spec.Style, out object? resObj) || resObj is not Style style)
            {
                throw new InvalidOperationException($"{caseId}.style: unknown style resource '{spec.Style}'");
            }
            el.Style = style;
        }
        if (!string.IsNullOrEmpty(spec.TemplateXaml))
        {
            if (el is not Control tplCtrl)
            {
                throw new InvalidOperationException($"{caseId}.template_xaml: '{spec.Control}' is not a Control");
            }
            tplCtrl.Template = (ControlTemplate)XamlReader.Load(spec.TemplateXaml);
        }
        if (!string.IsNullOrEmpty(spec.RichTextRtf))
        {
            if (el is not RichEditBox rtfBox)
            {
                throw new InvalidOperationException($"{caseId}.rich_text_rtf: only supported on RichEditBox");
            }
            rtfBox.Document.SetText(Microsoft.UI.Text.TextSetOptions.FormatRtf, spec.RichTextRtf);
        }

        if (!string.IsNullOrEmpty(spec.FlowDirection))
        {
            el.FlowDirection = ParseEnum<FlowDirection>(caseId, "flow_direction", spec.FlowDirection);
        }

        if (isChild && !string.IsNullOrEmpty(spec.Theme))
        {
            el.RequestedTheme = ParseEnum<ElementTheme>(caseId, "theme", spec.Theme);
        }

        if (spec.Items != null)
        {
            if (el is ItemsControl ic)
            {
                // WinUI's generated ListView label uses its own font for string items.
                // Set the requested family on the element that renders each label.
                FontFamily? labelFont = null;
                if (ic is ListView && spec.Properties != null &&
                    spec.Properties.TryGetValue("FontFamily", out var family))
                {
                    labelFont = new FontFamily(family.GetString() ?? "");
                }
                foreach (var item in spec.Items)
                {
                    if (labelFont == null) ic.Items.Add(item);
                    else ic.Items.Add(new TextBlock { Text = item, FontFamily = labelFont });
                }
            }
            else
            {
                throw new InvalidOperationException($"{caseId}.items: control '{spec.Control}' does not support items");
            }
        }

        if (spec.Properties != null)
        {
            foreach (var (prop, val) in spec.Properties)
            {
                ApplyProperty(caseId, el, prop, val, scaleFactor);
            }
        }

        if (spec.Children != null)
        {
            if (el is Panel panel)
            {
                var relPending = new List<(FrameworkElement child, string prop, string targetName)>();
                foreach (var childSpec in spec.Children)
                {
                    if (string.IsNullOrEmpty(childSpec.Id)) childSpec.Id = $"{caseId}.child";
                    var childEl = CreateElement(childSpec, scaleFactor, pendingStates, isChild: true);
                    panel.Children.Add(childEl);
                    if (panel is RelativePanel && childSpec.Properties != null)
                    {
                        foreach (var kv in childSpec.Properties)
                        {
                            if (kv.Key.StartsWith("RelativePanel.", StringComparison.Ordinal) &&
                                !kv.Key.EndsWith("WithPanel", StringComparison.Ordinal) &&
                                kv.Value.ValueKind == JsonValueKind.String)
                            {
                                relPending.Add((childEl, kv.Key, kv.Value.GetString() ?? ""));
                            }
                        }
                    }
                }
                if (panel is RelativePanel && relPending.Count > 0)
                {
                    var byName = new Dictionary<string, FrameworkElement>(StringComparer.Ordinal);
                    foreach (var c in panel.Children)
                    {
                        if (c is FrameworkElement fe && !string.IsNullOrEmpty(fe.Name))
                        {
                            byName[fe.Name] = fe;
                        }
                    }
                    foreach (var (childEl, rprop, tname) in relPending)
                    {
                        if (!byName.TryGetValue(tname, out var target))
                        {
                            throw new InvalidOperationException($"{caseId}.{rprop}: unknown sibling '{tname}'");
                        }
                        switch (rprop)
                        {
                            case "RelativePanel.LeftOf": RelativePanel.SetLeftOf(childEl, target); break;
                            case "RelativePanel.Above": RelativePanel.SetAbove(childEl, target); break;
                            case "RelativePanel.RightOf": RelativePanel.SetRightOf(childEl, target); break;
                            case "RelativePanel.Below": RelativePanel.SetBelow(childEl, target); break;
                            case "RelativePanel.AlignLeftWith": RelativePanel.SetAlignLeftWith(childEl, target); break;
                            case "RelativePanel.AlignTopWith": RelativePanel.SetAlignTopWith(childEl, target); break;
                            case "RelativePanel.AlignRightWith": RelativePanel.SetAlignRightWith(childEl, target); break;
                            case "RelativePanel.AlignBottomWith": RelativePanel.SetAlignBottomWith(childEl, target); break;
                            case "RelativePanel.AlignHorizontalCenterWith": RelativePanel.SetAlignHorizontalCenterWith(childEl, target); break;
                            case "RelativePanel.AlignVerticalCenterWith": RelativePanel.SetAlignVerticalCenterWith(childEl, target); break;
                            default: throw new InvalidOperationException($"{caseId}.{rprop}: unsupported RelativePanel relation");
                        }
                    }
                }
            }
            else if (el is Viewbox vb && spec.Children.Count == 1)
            {
                var childSpec = spec.Children[0];
                if (string.IsNullOrEmpty(childSpec.Id)) childSpec.Id = $"{caseId}.child";
                vb.Child = CreateElement(childSpec, scaleFactor, pendingStates, isChild: true);
            }
            else if (el is ContentControl cc && spec.Children.Count == 1)
            {
                var childSpec = spec.Children[0];
                if (string.IsNullOrEmpty(childSpec.Id)) childSpec.Id = $"{caseId}.content";
                cc.Content = CreateElement(childSpec, scaleFactor, pendingStates, isChild: true);
            }
            else if (el is Border border && spec.Children.Count == 1)
            {
                var childSpec = spec.Children[0];
                if (string.IsNullOrEmpty(childSpec.Id)) childSpec.Id = $"{caseId}.child";
                border.Child = CreateElement(childSpec, scaleFactor, pendingStates, isChild: true);
            }
            else if (el is ContentPresenter cp && spec.Children.Count == 1)
            {
                var childSpec = spec.Children[0];
                if (string.IsNullOrEmpty(childSpec.Id)) childSpec.Id = $"{caseId}.content";
                cp.Content = CreateElement(childSpec, scaleFactor, pendingStates, isChild: true);
            }
            else if (el is ItemsControl itemsCtrl)
            {
                foreach (var childSpec in spec.Children)
                {
                    if (string.IsNullOrEmpty(childSpec.Id)) childSpec.Id = $"{caseId}.item";
                    itemsCtrl.Items.Add(CreateElement(childSpec, scaleFactor, pendingStates, isChild: true));
                }
            }
            else
            {
                throw new InvalidOperationException($"{caseId}.children: control '{spec.Control}' cannot accept {spec.Children.Count} children");
            }
        }

        return el;
    }

    private static void ApplyProperty(string caseId, FrameworkElement el, string prop, JsonElement val, double scaleFactor)
    {
        switch (prop)
        {
            case "Name":
                el.Name = val.GetString() ?? "";
                break;
            case "Width":
                el.Width = val.GetDouble() * scaleFactor;
                break;
            case "Height":
                el.Height = val.GetDouble() * scaleFactor;
                break;
            case "MinWidth":
                el.MinWidth = val.GetDouble() * scaleFactor;
                break;
            case "MinHeight":
                el.MinHeight = val.GetDouble() * scaleFactor;
                break;
            case "MaxWidth":
                el.MaxWidth = val.GetDouble() * scaleFactor;
                break;
            case "MaxHeight":
                el.MaxHeight = val.GetDouble() * scaleFactor;
                break;
            case "HorizontalAlignment":
                el.HorizontalAlignment = ParseEnum<HorizontalAlignment>(caseId, prop, val.GetString() ?? "");
                break;
            case "VerticalAlignment":
                el.VerticalAlignment = ParseEnum<VerticalAlignment>(caseId, prop, val.GetString() ?? "");
                break;
            case "Margin":
                el.Margin = ScaleThickness(ParseThickness(caseId, prop, val), scaleFactor);
                break;
            case "IsEnabled":
                if (el is Control cEn) cEn.IsEnabled = val.GetBoolean();
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            case "IsTabStop":
                if (el is Control cTab) cTab.IsTabStop = val.GetBoolean();
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            case "TranslationZ":
                /* Elevation for ThemeShadow, in DIPs (Translation.Z); scale applies to X/Y only, as in WinUI. */
                el.Translation = new System.Numerics.Vector3(0f, 0f, (float)val.GetDouble());
                break;
            case "Shadow":
                if ((val.GetString() ?? "") != "ThemeShadow")
                {
                    throw new InvalidOperationException($"{caseId}.{prop}: only \"ThemeShadow\" is supported");
                }
                el.Shadow = new ThemeShadow();
                break;
            case "Title" when el is TitleBar title:
                title.Title = val.GetString() ?? "";
                break;
            case "Subtitle" when el is TitleBar subtitle:
                subtitle.Subtitle = val.GetString() ?? "";
                break;
            case "IconSource" when el is TitleBar iconBar && val.GetString() == "App":
                iconBar.IconSource = new ImageIconSource { ImageSource = captionIcon };
                break;
            case "LeftHeader" when el is TitleBar leftBar:
                leftBar.LeftHeader = new Button { Content = val.GetString(), Width = 64, FontFamily = leftBar.FontFamily };
                break;
            case "RightHeader" when el is TitleBar rightBar:
                rightBar.RightHeader = new Button { Content = val.GetString(), Width = 64, FontFamily = rightBar.FontFamily };
                break;
            case "Content" when el is TitleBar contentBar:
                var searchBox = new TextBox { Name = "CaptionSearch", PlaceholderText = val.GetString(),
                    Width = 160, FontFamily = contentBar.FontFamily };
                Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(searchBox, val.GetString() ?? "");
                var searchSlot = new Grid { Width = 160, Height = 32 };
                searchSlot.Children.Add(searchBox);
                searchSlot.Children.Add(new Image { Source = searchIcon, Width = 16, Height = 16, IsHitTestVisible = false,
                    HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0,0,8,0) });
                contentBar.Content = searchSlot;
                break;
            case "Content":
                if (el is ContentControl cc) cc.Content = val.GetString() ?? "";
                else if (el is ContentPresenter cpC) cpC.Content = val.GetString() ?? "";
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            case "Padding":
            {
                var pad = ScaleThickness(ParseThickness(caseId, prop, val), scaleFactor);
                if (el is Control cPad) cPad.Padding = pad;
                else if (el is Border bPad) bPad.Padding = pad;
                else if (el is ContentPresenter cpPad) cpPad.Padding = pad;
                else if (el is Grid gPad) gPad.Padding = pad;
                else if (el is StackPanel spPad) spPad.Padding = pad;
                else if (el is RelativePanel rpPad) rpPad.Padding = pad;
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            }
            case "BorderThickness":
            {
                var bt = ScaleThickness(ParseThickness(caseId, prop, val), scaleFactor);
                if (el is Control cBt) cBt.BorderThickness = bt;
                else if (el is Border bBt) bBt.BorderThickness = bt;
                else if (el is ContentPresenter cpBt) cpBt.BorderThickness = bt;
                else if (el is Grid gBt) gBt.BorderThickness = bt;
                else if (el is StackPanel spBt) spBt.BorderThickness = bt;
                else if (el is RelativePanel rpBt) rpBt.BorderThickness = bt;
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            }
            case "CornerRadius":
            {
                var cr = ParseCornerRadius(caseId, prop, val);
                var scaled = new CornerRadius(
                    cr.TopLeft * scaleFactor,
                    cr.TopRight * scaleFactor,
                    cr.BottomRight * scaleFactor,
                    cr.BottomLeft * scaleFactor);
                if (el is Border bCr) bCr.CornerRadius = scaled;
                else if (el is Control cCr) cCr.CornerRadius = scaled;
                else if (el is ContentPresenter cpCr) cpCr.CornerRadius = scaled;
                else if (el is RelativePanel rpCr) rpCr.CornerRadius = scaled;
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            }
            case "Background":
            {
                var brush = ParseBrush(caseId, prop, val, el.RequestedTheme);
                if (el is Border bBg) bBg.Background = brush;
                else if (el is Control cBg) cBg.Background = brush;
                else if (el is Panel pBg) pBg.Background = brush;
                else if (el is ContentPresenter cpBg) cpBg.Background = brush;
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            }
            case "Foreground":
            {
                var brush = ParseBrush(caseId, prop, val, el.RequestedTheme);
                if (el is Control cFg) cFg.Foreground = brush;
                else if (el is TextBlock tFg) tFg.Foreground = brush;
                else if (el is IconElement iFg) iFg.Foreground = brush;
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            }
            case "FontFamily":
            {
                var ff = new FontFamily(val.GetString() ?? "");
                if (el is Control cFf) cFf.FontFamily = ff;
                else if (el is TextBlock tFf) tFf.FontFamily = ff;
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            }
            case "FontSize":
            {
                double sz = val.GetDouble();
                if (el is Control cFs) cFs.FontSize = sz;
                else if (el is TextBlock tFs) tFs.FontSize = sz;
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            }
            case "Text":
                if (el is TextBlock tb) tb.Text = val.GetString() ?? "";
                else if (el is TextBox tbox) tbox.Text = val.GetString() ?? "";
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            case "TextWrapping":
                if (el is TextBlock tbWrap) tbWrap.TextWrapping = ParseEnum<TextWrapping>(caseId, prop, val.GetString() ?? "");
                else goto default;
                break;
            case "TextAlignment":
                if (el is TextBlock tbAlign) tbAlign.TextAlignment = ParseEnum<TextAlignment>(caseId, prop, val.GetString() ?? "");
                else goto default;
                break;
            case "LineHeight":
                if (el is TextBlock tbLh) tbLh.LineHeight = val.GetDouble() * scaleFactor;
                else goto default;
                break;
            case "PlaceholderText":
                if (el is TextBox tboxP) tboxP.PlaceholderText = val.GetString() ?? "";
                else goto default;
                break;
            case "Header":
                if (el is ToggleSwitch tsH) tsH.Header = val.GetString() ?? "";
                else if (el is TextBox tboxH) tboxH.Header = val.GetString() ?? "";
                else if (el is Slider slH) slH.Header = val.GetString() ?? "";
                else goto default;
                break;
            case "IsOn":
                if (el is ToggleSwitch tsOn) tsOn.IsOn = val.GetBoolean();
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            case "IsChecked":
                if (el is Microsoft.UI.Xaml.Controls.Primitives.ToggleButton tbChk) tbChk.IsChecked = val.ValueKind == JsonValueKind.Null ? null : val.GetBoolean();
                else goto default;
                break;
            case "Value":
                if (el is Microsoft.UI.Xaml.Controls.Primitives.RangeBase rbVal) rbVal.Value = val.GetDouble();
                else goto default;
                break;
            case "Minimum":
                if (el is Microsoft.UI.Xaml.Controls.Primitives.RangeBase rbMin) rbMin.Minimum = val.GetDouble();
                else goto default;
                break;
            case "Maximum":
                if (el is Microsoft.UI.Xaml.Controls.Primitives.RangeBase rbMax) rbMax.Maximum = val.GetDouble();
                else goto default;
                break;
            case "Orientation":
                if (el is StackPanel sp) sp.Orientation = ParseEnum<Orientation>(caseId, prop, val.GetString() ?? "");
                else goto default;
                break;
            case "Spacing":
                if (el is StackPanel spS) spS.Spacing = val.GetDouble() * scaleFactor;
                else goto default;
                break;
            case "RowSpacing":
                if (el is Grid grRs) grRs.RowSpacing = val.GetDouble() * scaleFactor;
                else goto default;
                break;
            case "ColumnSpacing":
                if (el is Grid grCs) grCs.ColumnSpacing = val.GetDouble() * scaleFactor;
                else goto default;
                break;
            case "Data":
                if (el is PathIcon pi)
                {
                    string pathData = val.GetString() ?? "";
                    var geom = (Geometry)XamlReader.Load(
                        $"<Geometry xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>{System.Security.SecurityElement.Escape(pathData)}</Geometry>");
                    pi.Data = geom;
                }
                else if (el is Microsoft.UI.Xaml.Shapes.Path shapePath)
                {
                    string pathData = val.GetString() ?? "";
                    var tmp = (Microsoft.UI.Xaml.Shapes.Path)XamlReader.Load(
                        $"<Path xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Data='{System.Security.SecurityElement.Escape(pathData)}'/>");
                    var geom = tmp.Data;
                    tmp.Data = null;
                    shapePath.Data = geom;
                }
                else throw new InvalidOperationException($"{caseId}.{prop}: not supported on {el.GetType().Name}");
                break;
            case "StrokeDashArray":
                if (el is Microsoft.UI.Xaml.Shapes.Shape shDash && val.ValueKind == JsonValueKind.Array)
                {
                    var dc = new DoubleCollection();
                    foreach (var item in val.EnumerateArray()) dc.Add(item.GetDouble());
                    shDash.StrokeDashArray = dc;
                }
                else throw new InvalidOperationException($"{caseId}.{prop}: requires a Shape and JSON number array");
                break;
            case "RowDefinitions":
                if (el is Grid grRows && val.ValueKind == JsonValueKind.Array)
                {
                    grRows.RowDefinitions.Clear();
                    foreach (var item in val.EnumerateArray())
                    {
                        var rd = new RowDefinition();
                        if (item.ValueKind == JsonValueKind.Object)
                        {
                            if (item.TryGetProperty("length", out var lenEl)) rd.Height = ParseGridLength(caseId, prop, lenEl, scaleFactor);
                            if (item.TryGetProperty("min", out var minEl)) rd.MinHeight = minEl.GetDouble() * scaleFactor;
                            if (item.TryGetProperty("max", out var maxEl)) rd.MaxHeight = maxEl.GetDouble() * scaleFactor;
                        }
                        else
                        {
                            rd.Height = ParseGridLength(caseId, prop, item, scaleFactor);
                        }
                        grRows.RowDefinitions.Add(rd);
                    }
                }
                else throw new InvalidOperationException($"{caseId}.{prop}: requires a Grid and JSON array");
                break;
            case "ColumnDefinitions":
                if (el is Grid grCols && val.ValueKind == JsonValueKind.Array)
                {
                    grCols.ColumnDefinitions.Clear();
                    foreach (var item in val.EnumerateArray())
                    {
                        var cd = new ColumnDefinition();
                        if (item.ValueKind == JsonValueKind.Object)
                        {
                            if (item.TryGetProperty("length", out var lenEl)) cd.Width = ParseGridLength(caseId, prop, lenEl, scaleFactor);
                            if (item.TryGetProperty("min", out var minEl)) cd.MinWidth = minEl.GetDouble() * scaleFactor;
                            if (item.TryGetProperty("max", out var maxEl)) cd.MaxWidth = maxEl.GetDouble() * scaleFactor;
                        }
                        else
                        {
                            cd.Width = ParseGridLength(caseId, prop, item, scaleFactor);
                        }
                        grCols.ColumnDefinitions.Add(cd);
                    }
                }
                else throw new InvalidOperationException($"{caseId}.{prop}: requires a Grid and JSON array");
                break;
            case "Grid.Row":
                Grid.SetRow(el, val.GetInt32());
                break;
            case "Grid.Column":
                Grid.SetColumn(el, val.GetInt32());
                break;
            case "Grid.RowSpan":
                Grid.SetRowSpan(el, val.GetInt32());
                break;
            case "Grid.ColumnSpan":
                Grid.SetColumnSpan(el, val.GetInt32());
                break;
            case "Canvas.Left":
                Canvas.SetLeft(el, val.GetDouble() * scaleFactor);
                break;
            case "Canvas.Top":
                Canvas.SetTop(el, val.GetDouble() * scaleFactor);
                break;
            case "Canvas.ZIndex":
                Canvas.SetZIndex(el, val.GetInt32());
                break;
            case "VariableSizedWrapGrid.RowSpan":
                VariableSizedWrapGrid.SetRowSpan(el, val.GetInt32());
                break;
            case "VariableSizedWrapGrid.ColumnSpan":
                VariableSizedWrapGrid.SetColumnSpan(el, val.GetInt32());
                break;
            case "RelativePanel.AlignLeftWithPanel":
                RelativePanel.SetAlignLeftWithPanel(el, val.GetBoolean());
                break;
            case "RelativePanel.AlignTopWithPanel":
                RelativePanel.SetAlignTopWithPanel(el, val.GetBoolean());
                break;
            case "RelativePanel.AlignRightWithPanel":
                RelativePanel.SetAlignRightWithPanel(el, val.GetBoolean());
                break;
            case "RelativePanel.AlignBottomWithPanel":
                RelativePanel.SetAlignBottomWithPanel(el, val.GetBoolean());
                break;
            case "RelativePanel.AlignHorizontalCenterWithPanel":
                RelativePanel.SetAlignHorizontalCenterWithPanel(el, val.GetBoolean());
                break;
            case "RelativePanel.AlignVerticalCenterWithPanel":
                RelativePanel.SetAlignVerticalCenterWithPanel(el, val.GetBoolean());
                break;
            case "RelativePanel.LeftOf":
            case "RelativePanel.Above":
            case "RelativePanel.RightOf":
            case "RelativePanel.Below":
            case "RelativePanel.AlignLeftWith":
            case "RelativePanel.AlignTopWith":
            case "RelativePanel.AlignRightWith":
            case "RelativePanel.AlignBottomWith":
            case "RelativePanel.AlignHorizontalCenterWith":
            case "RelativePanel.AlignVerticalCenterWith":
                /* Resolved by parent RelativePanel after all siblings are instantiated. */
                break;
            default:
            {
                var propInfo = el.GetType().GetProperty(prop);
                if (propInfo == null || !propInfo.CanWrite)
                {
                    throw new InvalidOperationException($"{caseId}.{prop}: unknown property '{prop}' on {el.GetType().Name}");
                }
                Type pt = Nullable.GetUnderlyingType(propInfo.PropertyType) ?? propInfo.PropertyType;
                object? converted;
                if (val.ValueKind == JsonValueKind.Null && (!propInfo.PropertyType.IsValueType || Nullable.GetUnderlyingType(propInfo.PropertyType) != null))
                {
                    converted = null;
                }
                else if (pt == typeof(int)) converted = val.GetInt32();
                else if (pt == typeof(double))
                {
                    double dv = val.GetDouble();
                    if (prop is "ItemWidth" or "ItemHeight" or "RowSpacing" or "ColumnSpacing" or "Spacing")
                    {
                        dv *= scaleFactor;
                    }
                    converted = dv;
                }
                else if (pt == typeof(bool)) converted = val.GetBoolean();
                else if (pt == typeof(string) || pt == typeof(object)) converted = val.ValueKind == JsonValueKind.String ? val.GetString() : val.ToString();
                else if (pt.IsEnum) converted = Enum.Parse(pt, val.GetString() ?? "", ignoreCase: false);
                else if (pt == typeof(Thickness))
                {
                    var th = ParseThickness(caseId, prop, val);
                    converted = (scaleFactor == 1.0) ? th : new Thickness(th.Left * scaleFactor, th.Top * scaleFactor, th.Right * scaleFactor, th.Bottom * scaleFactor);
                }
                else if (pt == typeof(CornerRadius)) converted = ParseCornerRadius(caseId, prop, val);
                else if (pt == typeof(Brush)) converted = ParseBrush(caseId, prop, val, el.RequestedTheme);
                else if (pt == typeof(FontFamily)) converted = new FontFamily(val.GetString() ?? "");
                else throw new InvalidOperationException($"{caseId}.{prop}: unsupported property type '{propInfo.PropertyType.Name}' on {el.GetType().Name}");
                propInfo.SetValue(el, converted);
                break;
            }
        }
    }

    private static Windows.Foundation.Point ParsePoint(string caseId, string prop, JsonElement val)
    {
        if (val.ValueKind == JsonValueKind.Array && val.GetArrayLength() == 2)
        {
            return new Windows.Foundation.Point(val[0].GetDouble(), val[1].GetDouble());
        }
        throw new InvalidOperationException($"{caseId}.{prop}: expected [x, y] point array");
    }

    private static Brush? ResolveThemeBrushInDict(ResourceDictionary dict, string themeKey, string key)
    {
        if (dict.ThemeDictionaries != null)
        {
            if (dict.ThemeDictionaries.TryGetValue(themeKey, out object? tdObj) && tdObj is ResourceDictionary td &&
                td.TryGetValue(key, out object? v) && v is Brush b)
            {
                return b;
            }
            if (themeKey == "Dark" && dict.ThemeDictionaries.TryGetValue("Default", out object? defObj) &&
                defObj is ResourceDictionary defTd && defTd.TryGetValue(key, out object? dv) && dv is Brush db)
            {
                return db;
            }
        }
        if (dict.MergedDictionaries != null)
        {
            for (int i = dict.MergedDictionaries.Count - 1; i >= 0; i--)
            {
                var found = ResolveThemeBrushInDict(dict.MergedDictionaries[i], themeKey, key);
                if (found != null) return found;
            }
        }
        if (dict.TryGetValue(key, out object? top) && top is Brush tb) return tb;
        return null;
    }

    private static Brush ParseBrush(string caseId, string prop, JsonElement val, ElementTheme theme)
    {
        if (val.ValueKind == JsonValueKind.String)
        {
            return new SolidColorBrush(ParseColor(caseId, prop, val.GetString() ?? ""));
        }
        if (val.ValueKind == JsonValueKind.Object)
        {
            string kind = val.TryGetProperty("kind", out var kEl) ? (kEl.GetString() ?? "") : "";
            if (kind == "ThemeResource")
            {
                string key = val.GetProperty("key").GetString() ?? "";
                string themeKey = theme == ElementTheme.Light ? "Light" : "Dark";
                var resolved = ResolveThemeBrushInDict(Current.Resources, themeKey, key);
                if (resolved == null)
                {
                    throw new InvalidOperationException($"{caseId}.{prop}: ThemeResource brush '{key}' not found for theme '{themeKey}'");
                }
                return resolved;
            }
            if (kind == "LinearGradient")
            {
                var lg = new LinearGradientBrush();
                if (val.TryGetProperty("start", out var st)) lg.StartPoint = ParsePoint(caseId, prop + ".start", st);
                if (val.TryGetProperty("end", out var en)) lg.EndPoint = ParsePoint(caseId, prop + ".end", en);
                if (val.TryGetProperty("mapping", out var mp)) lg.MappingMode = Enum.Parse<BrushMappingMode>(mp.GetString() ?? "RelativeToBoundingBox");
                if (val.TryGetProperty("spread", out var sp)) lg.SpreadMethod = Enum.Parse<GradientSpreadMethod>(sp.GetString() ?? "Pad");
                if (val.TryGetProperty("stops", out var stopsEl) && stopsEl.ValueKind == JsonValueKind.Array)
                {
                    foreach (var s in stopsEl.EnumerateArray())
                    {
                        lg.GradientStops.Add(new GradientStop
                        {
                            Offset = s.GetProperty("offset").GetDouble(),
                            Color = ParseColor(caseId, prop + ".stop", s.GetProperty("color").GetString() ?? ""),
                        });
                    }
                }
                return lg;
            }
            if (kind == "RadialGradient")
            {
                var rg = new RadialGradientBrush();
                if (val.TryGetProperty("center", out var ce)) rg.Center = ParsePoint(caseId, prop + ".center", ce);
                if (val.TryGetProperty("origin", out var og)) rg.GradientOrigin = ParsePoint(caseId, prop + ".origin", og);
                if (val.TryGetProperty("radius_x", out var rx)) rg.RadiusX = rx.GetDouble();
                if (val.TryGetProperty("radius_y", out var ry)) rg.RadiusY = ry.GetDouble();
                if (val.TryGetProperty("mapping", out var mp)) rg.MappingMode = Enum.Parse<BrushMappingMode>(mp.GetString() ?? "RelativeToBoundingBox");
                if (val.TryGetProperty("spread", out var sp)) rg.SpreadMethod = Enum.Parse<GradientSpreadMethod>(sp.GetString() ?? "Pad");
                if (val.TryGetProperty("stops", out var stopsEl) && stopsEl.ValueKind == JsonValueKind.Array)
                {
                    foreach (var s in stopsEl.EnumerateArray())
                    {
                        rg.GradientStops.Add(new GradientStop
                        {
                            Offset = s.GetProperty("offset").GetDouble(),
                            Color = ParseColor(caseId, prop + ".stop", s.GetProperty("color").GetString() ?? ""),
                        });
                    }
                }
                return rg;
            }
        }
        throw new InvalidOperationException($"{caseId}.{prop}: unsupported brush JSON");
    }

    private static Thickness ScaleThickness(Thickness t, double scaleFactor)
    {
        if (Math.Abs(scaleFactor - 1.0) < 1e-9) return t;
        return new Thickness(t.Left * scaleFactor, t.Top * scaleFactor, t.Right * scaleFactor, t.Bottom * scaleFactor);
    }

    private static GridLength ParseGridLength(string caseId, string prop, JsonElement val, double scaleFactor = 1.0)
    {
        if (val.ValueKind == JsonValueKind.Number)
        {
            return new GridLength(val.GetDouble() * scaleFactor, GridUnitType.Pixel);
        }
        string s = (val.GetString() ?? "").Trim();
        if (string.Equals(s, "Auto", StringComparison.OrdinalIgnoreCase))
        {
            return GridLength.Auto;
        }
        if (s.EndsWith("*", StringComparison.Ordinal))
        {
            string prefix = s.Substring(0, s.Length - 1).Trim();
            double weight = string.IsNullOrEmpty(prefix) ? 1.0 : double.Parse(prefix, CultureInfo.InvariantCulture);
            return new GridLength(weight, GridUnitType.Star);
        }
        if (double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out double px))
        {
            return new GridLength(px * scaleFactor, GridUnitType.Pixel);
        }
        throw new InvalidOperationException($"{caseId}.{prop}: invalid GridLength '{s}'");
    }

    internal static (int WaitMs, int SettleMs) PlanGeneratedTransitionWait(string caseId, string stateName, int genMs, int elapsedMs, int timeoutMs)
    {
        if (genMs > timeoutMs)
        {
            throw new InvalidOperationException($"{caseId}: transition duration ({genMs}ms) for state '{stateName}' exceeds timeout {timeoutMs}ms");
        }
        if (elapsedMs > timeoutMs)
        {
            throw new InvalidOperationException($"{caseId}: transition duration for state '{stateName}' exceeded combined {timeoutMs}ms budget");
        }
        int waitMs = Math.Max(0, genMs - elapsedMs);
        int budgetLeft = timeoutMs - elapsedMs;
        if (waitMs > budgetLeft)
        {
            throw new InvalidOperationException($"{caseId}: transition duration for state '{stateName}' exceeded combined {timeoutMs}ms budget");
        }
        int settleMs = Math.Min(40, Math.Max(0, budgetLeft - waitMs));
        return (waitMs, settleMs);
    }

    private static VisualTransition? FindMatchingTransition(VisualStateGroup group, string? fromState, string toState)
    {
        VisualTransition? exact = null;
        VisualTransition? toOnly = null;
        VisualTransition? fromOnly = null;
        VisualTransition? fallback = null;
        foreach (var t in group.Transitions)
        {
            bool matchFrom = !string.IsNullOrEmpty(t.From) && string.Equals(t.From, fromState, StringComparison.Ordinal);
            bool emptyFrom = string.IsNullOrEmpty(t.From);
            bool matchTo = !string.IsNullOrEmpty(t.To) && string.Equals(t.To, toState, StringComparison.Ordinal);
            bool emptyTo = string.IsNullOrEmpty(t.To);
            if (matchFrom && matchTo) exact = t;
            else if (emptyFrom && matchTo) toOnly = t;
            else if (matchFrom && emptyTo) fromOnly = t;
            else if (emptyFrom && emptyTo) fallback = t;
        }
        return exact ?? toOnly ?? fromOnly ?? fallback;
    }

    private static async Task<bool> ApplyVisualStateAsync(string caseId, Control control, string stateName, bool useTransitions, int timeoutMs = 3000)
    {
        control.ApplyTemplate();
        VisualStateGroup? foundGroup = null;
        VisualState? foundState = null;

        int childCount = VisualTreeHelper.GetChildrenCount(control);
        for (int i = 0; i < childCount && foundState == null; i++)
        {
            if (VisualTreeHelper.GetChild(control, i) is FrameworkElement root)
            {
                var groups = VisualStateManager.GetVisualStateGroups(root);
                if (groups == null) continue;
                foreach (var g in groups)
                {
                    foreach (var s in g.States)
                    {
                        if (string.Equals(s.Name, stateName, StringComparison.Ordinal))
                        {
                            foundGroup = g;
                            foundState = s;
                            break;
                        }
                    }
                    if (foundState != null) break;
                }
            }
        }

        if (foundState == null)
        {
            throw new InvalidOperationException($"{caseId}: visual state '{stateName}' not found on {control.GetType().Name}");
        }

        string? fromState = foundGroup?.CurrentState?.Name;
        bool alreadyActive = foundGroup != null && string.Equals(fromState, stateName, StringComparison.Ordinal);
        Storyboard? stateSb = foundState.Storyboard;
        VisualTransition? transition = (!alreadyActive && useTransitions && foundGroup != null)
            ? FindMatchingTransition(foundGroup, fromState, stateName)
            : null;
        Storyboard? transSb = transition?.Storyboard;

        TaskCompletionSource<bool>? stateCompleted = null;
        EventHandler<object>? onStateCompleted = null;
        TaskCompletionSource<bool>? transCompleted = null;
        EventHandler<object>? onTransCompleted = null;
        bool storyboardCompleted = false;

        if ((!alreadyActive && stateSb != null)
            || (alreadyActive && stateSb != null && stateSb.GetCurrentState() == ClockState.Active))
        {
            stateCompleted = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            onStateCompleted = (_, _) => stateCompleted.TrySetResult(true);
            stateSb.Completed += onStateCompleted;
        }
        if (!alreadyActive && transSb != null)
        {
            transCompleted = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            onTransCompleted = (_, _) => transCompleted.TrySetResult(true);
            transSb.Completed += onTransCompleted;
        }

        try
        {
            if (!VisualStateManager.GoToState(control, stateName, useTransitions))
            {
                throw new InvalidOperationException($"{caseId}: GoToState('{stateName}') returned false on {control.GetType().Name}");
            }

            var sw = System.Diagnostics.Stopwatch.StartNew();
            if (transCompleted != null)
            {
                int remTrans = Math.Max(0, timeoutMs - (int)sw.ElapsedMilliseconds);
                var finished = await Task.WhenAny(transCompleted.Task, Task.Delay(remTrans));
                if (finished == transCompleted.Task)
                {
                    storyboardCompleted = true;
                }
                else
                {
                    throw new InvalidOperationException($"{caseId}: transition storyboard for state '{stateName}' did not complete within {timeoutMs}ms (use_transitions={useTransitions})");
                }
            }
            if (transition != null && transition.GeneratedDuration.HasTimeSpan && transition.GeneratedDuration.TimeSpan > TimeSpan.Zero)
            {
                int genMs = (int)Math.Ceiling(transition.GeneratedDuration.TimeSpan.TotalMilliseconds);
                var (waitMs, settleMs) = PlanGeneratedTransitionWait(caseId, stateName, genMs, (int)sw.ElapsedMilliseconds, timeoutMs);
                if (waitMs > 0)
                {
                    await Task.Delay(waitMs);
                }
                int settleCap = Math.Min(settleMs, timeoutMs - (int)sw.ElapsedMilliseconds);
                if (settleCap < 0)
                {
                    throw new InvalidOperationException($"{caseId}: transition duration for state '{stateName}' exceeded combined {timeoutMs}ms budget");
                }
                if (settleCap > 0)
                {
                    await Task.Delay(settleCap);
                }
                if (sw.ElapsedMilliseconds > timeoutMs)
                {
                    throw new InvalidOperationException($"{caseId}: transition duration for state '{stateName}' exceeded combined {timeoutMs}ms budget");
                }
                storyboardCompleted = true;
            }

            if (stateCompleted != null)
            {
                int remState = Math.Max(0, timeoutMs - (int)sw.ElapsedMilliseconds);
                var finished = await Task.WhenAny(stateCompleted.Task, Task.Delay(remState));
                if (finished == stateCompleted.Task)
                {
                    storyboardCompleted = true;
                }
                else
                {
                    throw new InvalidOperationException($"{caseId}: storyboard for state '{stateName}' did not complete within combined {timeoutMs}ms budget (use_transitions={useTransitions})");
                }
            }
        }
        finally
        {
            if (stateSb != null && onStateCompleted != null)
            {
                stateSb.Completed -= onStateCompleted;
            }
            if (transSb != null && onTransCompleted != null)
            {
                transSb.Completed -= onTransCompleted;
            }
        }

        await Task.Delay(120);
        return storyboardCompleted;
    }

    private static async Task<(byte[] Pixels, int Width, int Height)> CaptureSettledAsync(FrameworkElement target, string label, int width = 0, int height = 0)
    {
        var bitmap = new RenderTargetBitmap();
        byte[] pixels = [];
        for (int same = 0, tries = 0; same < 3; tries++)
        {
            if (tries == 100)
            {
                throw new InvalidOperationException($"{label}: the picture does not settle");
            }
            if (width > 0) await bitmap.RenderAsync(target, width, height);
            else await bitmap.RenderAsync(target);
            var next = (await bitmap.GetPixelsAsync()).ToArray();
            same = next.AsSpan().SequenceEqual(pixels) ? same + 1 : 0;
            pixels = next;
            await Task.Delay(60);
        }
        return (pixels, bitmap.PixelWidth, bitmap.PixelHeight);
    }

    private static List<int[]> MergeRanges(List<int[]> raw)
    {
        if (raw.Count == 0) return raw;
        raw.Sort((a, b) => a[0] != b[0] ? a[0].CompareTo(b[0]) : a[1].CompareTo(b[1]));
        var merged = new List<int[]> { new[] { raw[0][0], raw[0][1] } };
        for (int i = 1; i < raw.Count; i++)
        {
            var last = merged[^1];
            if (raw[i][0] <= last[1] + 1)
            {
                if (raw[i][1] > last[1]) last[1] = raw[i][1];
            }
            else
            {
                merged.Add(new[] { raw[i][0], raw[i][1] });
            }
        }
        return merged;
    }

    private static List<int[]> IntersectRanges(List<int[]> a, List<int[]> b)
    {
        var outList = new List<int[]>();
        int i = 0, j = 0;
        while (i < a.Count && j < b.Count)
        {
            int lo = Math.Max(a[i][0], b[j][0]);
            int hi = Math.Min(a[i][1], b[j][1]);
            if (lo <= hi) outList.Add(new[] { lo, hi });
            if (a[i][1] < b[j][1]) i++; else j++;
        }
        return outList;
    }

    private static List<int[]> ReadSingleFaceCmapRanges(byte[] data, int sfntOffset)
    {
        var ranges = new List<int[]>();
        static ushort U16(byte[] b, int o) => (ushort)((b[o] << 8) | b[o + 1]);
        static short I16(byte[] b, int o) => (short)((b[o] << 8) | b[o + 1]);
        static uint U32(byte[] b, int o) => ((uint)b[o] << 24) | ((uint)b[o + 1] << 16) | ((uint)b[o + 2] << 8) | b[o + 3];
        if (sfntOffset < 0 || sfntOffset + 12 > data.Length) return ranges;
        int numTables = U16(data, sfntOffset + 4);
        int cmapOff = -1;
        for (int i = 0; i < numTables; i++)
        {
            int rec = sfntOffset + 12 + i * 16;
            if (rec + 16 > data.Length) break;
            if (data[rec] == (byte)'c' && data[rec + 1] == (byte)'m' && data[rec + 2] == (byte)'a' && data[rec + 3] == (byte)'p')
            {
                cmapOff = (int)U32(data, rec + 8);
                break;
            }
        }
        if (cmapOff < 0 || cmapOff + 4 > data.Length) return ranges;
        int numSub = U16(data, cmapOff + 2);
        int bestOff = -1;
        int bestFmt = -1;
        for (int i = 0; i < numSub; i++)
        {
            int sr = cmapOff + 4 + i * 8;
            if (sr + 8 > data.Length) break;
            ushort pid = U16(data, sr);
            int subOff = cmapOff + (int)U32(data, sr + 4);
            if ((pid == 3 || pid == 0) && subOff >= 0 && subOff + 4 <= data.Length)
            {
                ushort fmt = U16(data, subOff);
                if (fmt == 12) { bestOff = subOff; bestFmt = 12; break; }
                if (fmt == 4 && bestFmt != 4) { bestOff = subOff; bestFmt = 4; }
            }
        }
        if (bestFmt == 12 && bestOff + 16 <= data.Length)
        {
            uint nGroups = U32(data, bestOff + 12);
            for (uint g = 0; g < nGroups; g++)
            {
                int go = bestOff + 16 + (int)g * 12;
                if (go + 12 > data.Length) break;
                int st = (int)U32(data, go);
                int en = (int)U32(data, go + 4);
                uint startGid = U32(data, go + 8);
                if (startGid == 0)
                {
                    if (st < en) ranges.Add(new[] { st + 1, en });
                }
                else
                {
                    ranges.Add(new[] { st, en });
                }
            }
        }
        else if (bestFmt == 4 && bestOff + 14 <= data.Length)
        {
            int segCount = U16(data, bestOff + 6) / 2;
            int endOff = bestOff + 14;
            int startOff = endOff + segCount * 2 + 2;
            int deltaOff = startOff + segCount * 2;
            int rangeOff = deltaOff + segCount * 2;
            for (int s = 0; s < segCount; s++)
            {
                if (rangeOff + s * 2 + 2 > data.Length) break;
                int st = U16(data, startOff + s * 2);
                int en = U16(data, endOff + s * 2);
                if (st == 0xFFFF && en == 0xFFFF) break;
                int delta = I16(data, deltaOff + s * 2);
                int ro = U16(data, rangeOff + s * 2);
                int curStart = -1;
                for (int c = st; c <= en; c++)
                {
                    int gid;
                    if (ro == 0)
                    {
                        gid = (c + delta) & 0xFFFF;
                    }
                    else
                    {
                        int glyphIdxOff = rangeOff + s * 2 + ro + (c - st) * 2;
                        if (glyphIdxOff + 2 > data.Length) { gid = 0; }
                        else
                        {
                            int rawGid = U16(data, glyphIdxOff);
                            gid = rawGid == 0 ? 0 : ((rawGid + delta) & 0xFFFF);
                        }
                    }
                    if (gid != 0)
                    {
                        if (curStart < 0) curStart = c;
                    }
                    else if (curStart >= 0)
                    {
                        ranges.Add(new[] { curStart, c - 1 });
                        curStart = -1;
                    }
                }
                if (curStart >= 0) ranges.Add(new[] { curStart, en });
            }
        }
        return MergeRanges(ranges);
    }

    private static List<int[]> ReadFontCmapRanges(string fontPath)
    {
        if (!File.Exists(fontPath)) return new List<int[]>();
        byte[] data = File.ReadAllBytes(fontPath);
        if (data.Length < 12) return new List<int[]>();
        static uint U32(byte[] b, int o) => ((uint)b[o] << 24) | ((uint)b[o + 1] << 16) | ((uint)b[o + 2] << 8) | b[o + 3];
        if (data[0] == (byte)'t' && data[1] == (byte)'t' && data[2] == (byte)'c' && data[3] == (byte)'f')
        {
            if (data.Length < 16) return new List<int[]>();
            uint numFonts = U32(data, 8);
            if (numFonts == 0 || 12 + numFonts * 4 > (uint)data.Length) return new List<int[]>();
            List<int[]>? acc = null;
            for (uint fi = 0; fi < numFonts; fi++)
            {
                int off = (int)U32(data, 12 + (int)fi * 4);
                var faceRanges = ReadSingleFaceCmapRanges(data, off);
                if (faceRanges.Count == 0) return new List<int[]>();
                acc = acc == null ? faceRanges : IntersectRanges(acc, faceRanges);
                if (acc.Count == 0) return acc;
            }
            return acc ?? new List<int[]>();
        }
        return ReadSingleFaceCmapRanges(data, 0);
    }

    private static List<string> ReadSingleFaceFamilyNames(byte[] data, int sfntOffset)
    {
        var names16 = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var names1 = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        if (sfntOffset < 0 || sfntOffset + 12 > data.Length) return new List<string>();
        static ushort U16(byte[] b, int o) => (ushort)((b[o] << 8) | b[o + 1]);
        static uint U32(byte[] b, int o) => ((uint)b[o] << 24) | ((uint)b[o + 1] << 16) | ((uint)b[o + 2] << 8) | b[o + 3];
        int numTables = U16(data, sfntOffset + 4);
        int nameOff = -1;
        int nameLen = 0;
        for (int i = 0; i < numTables; i++)
        {
            int rec = sfntOffset + 12 + i * 16;
            if (rec + 16 > data.Length) break;
            if (data[rec] == (byte)'n' && data[rec + 1] == (byte)'a' && data[rec + 2] == (byte)'m' && data[rec + 3] == (byte)'e')
            {
                nameOff = (int)U32(data, rec + 8);
                nameLen = (int)U32(data, rec + 12);
                break;
            }
        }
        if (nameOff < 0 || nameOff + 6 > data.Length || nameOff + nameLen > data.Length) return new List<string>();
        int count = U16(data, nameOff + 2);
        int strBase = nameOff + U16(data, nameOff + 4);
        for (int i = 0; i < count; i++)
        {
            int r = nameOff + 6 + i * 12;
            if (r + 12 > nameOff + nameLen) break;
            ushort platformId = U16(data, r);
            ushort encodingId = U16(data, r + 2);
            ushort nameId = U16(data, r + 6);
            if (nameId != 1 && nameId != 16) continue;
            ushort len = U16(data, r + 8);
            ushort off = U16(data, r + 10);
            int start = strBase + off;
            if (start < 0 || start + len > nameOff + nameLen || len == 0) continue;
            string? decoded = null;
            if ((platformId == 3 && (encodingId == 1 || encodingId == 10)) || platformId == 0)
            {
                decoded = System.Text.Encoding.BigEndianUnicode.GetString(data, start, len);
            }
            else if (platformId == 1 && encodingId == 0)
            {
                bool pureAscii = true;
                for (int bi = 0; bi < len; bi++)
                {
                    byte b = data[start + bi];
                    if (b < 0x20 || b > 0x7E) { pureAscii = false; break; }
                }
                if (pureAscii) decoded = System.Text.Encoding.ASCII.GetString(data, start, len);
            }
            if (string.IsNullOrWhiteSpace(decoded)) continue;
            string norm = decoded.Trim().ToLowerInvariant();
            if (nameId == 16) names16.Add(norm);
            else names1.Add(norm);
        }
        var result = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var n in names16) result.Add(n);
        foreach (var n in names1) result.Add(n);
        return result.OrderBy(s => s, StringComparer.Ordinal).ToList();
    }

    private static List<(List<string> Families, List<int[]> Ranges)> ReadFontFileFaces(string fontPath, HashSet<string>? parseCmapOnlyFor = null)
    {
        var outFaces = new List<(List<string>, List<int[]>)>();
        if (!File.Exists(fontPath)) return outFaces;
        byte[] data;
        try { data = File.ReadAllBytes(fontPath); }
        catch { return outFaces; }
        if (data.Length < 12) return outFaces;
        static uint U32(byte[] b, int o) => ((uint)b[o] << 24) | ((uint)b[o + 1] << 16) | ((uint)b[o + 2] << 8) | b[o + 3];
        if (data[0] == (byte)'t' && data[1] == (byte)'t' && data[2] == (byte)'c' && data[3] == (byte)'f')
        {
            if (data.Length < 16) return outFaces;
            uint numFonts = U32(data, 8);
            if (numFonts == 0 || 12 + numFonts * 4 > (uint)data.Length) return outFaces;
            for (uint fi = 0; fi < numFonts; fi++)
            {
                int off = (int)U32(data, 12 + (int)fi * 4);
                var fams = ReadSingleFaceFamilyNames(data, off);
                if (fams.Count > 0)
                {
                    bool needCmap = parseCmapOnlyFor == null || fams.Any(f => parseCmapOnlyFor.Contains(f));
                    outFaces.Add((fams, needCmap ? ReadSingleFaceCmapRanges(data, off) : new List<int[]>()));
                }
            }
            return outFaces;
        }
        var singleFams = ReadSingleFaceFamilyNames(data, 0);
        if (singleFams.Count > 0)
        {
            bool needCmap = parseCmapOnlyFor == null || singleFams.Any(f => parseCmapOnlyFor.Contains(f));
            outFaces.Add((singleFams, needCmap ? ReadSingleFaceCmapRanges(data, 0) : new List<int[]>()));
        }
        return outFaces;
    }

    private static List<Dictionary<string, string>> CollectRenderedText(DependencyObject root)
    {
        var items = new List<Dictionary<string, string>>();
        void Walk(DependencyObject obj)
        {
            if (obj is UIElement uie && (uie.Visibility != Visibility.Visible || uie.Opacity <= 0.0))
            {
                return;
            }
            if (obj is TextBlock tb)
            {
                if (!string.IsNullOrEmpty(tb.Text))
                {
                    string tbText = tb.IsTextTrimmed ? (tb.Text + "\u2026") : tb.Text;
                    items.Add(new Dictionary<string, string>
                    {
                        ["element"] = string.IsNullOrEmpty(tb.Name) ? "TextBlock" : $"TextBlock:{tb.Name}",
                        ["font"] = tb.FontFamily?.Source ?? "",
                        ["text"] = tbText,
                    });
                }
            }
            else if (obj is RichTextBlock rtb)
            {
                string font = rtb.FontFamily?.Source ?? "";
                string elemName = string.IsNullOrEmpty(rtb.Name) ? "RichTextBlock" : $"RichTextBlock:{rtb.Name}";
                bool addedAny = false;
                foreach (var block in rtb.Blocks)
                {
                    if (block is Microsoft.UI.Xaml.Documents.Paragraph para)
                    {
                        foreach (var inline in para.Inlines)
                        {
                            if (inline is Microsoft.UI.Xaml.Documents.Run run && !string.IsNullOrEmpty(run.Text))
                            {
                                addedAny = true;
                                items.Add(new Dictionary<string, string>
                                {
                                    ["element"] = elemName,
                                    ["font"] = run.FontFamily?.Source ?? font,
                                    ["text"] = run.Text,
                                });
                            }
                        }
                    }
                }
                if (addedAny && rtb.IsTextTrimmed)
                {
                    items.Add(new Dictionary<string, string>
                    {
                        ["element"] = elemName,
                        ["font"] = font,
                        ["text"] = "\u2026",
                    });
                }
            }
            else if (obj is TextBox tbox)
            {
                if (!string.IsNullOrEmpty(tbox.Text))
                {
                    items.Add(new Dictionary<string, string>
                    {
                        ["element"] = string.IsNullOrEmpty(tbox.Name) ? "TextBox" : $"TextBox:{tbox.Name}",
                        ["font"] = tbox.FontFamily?.Source ?? "",
                        ["text"] = tbox.Text,
                    });
                }
            }
            else if (obj is RichEditBox reb)
            {
                string elemName = string.IsNullOrEmpty(reb.Name) ? "RichEditBox" : $"RichEditBox:{reb.Name}";
                string fallbackFont = reb.FontFamily?.Source ?? "";
                var range = reb.Document.GetRange(0, 0);
                int pos = 0;
                while (range.Expand(Microsoft.UI.Text.TextRangeUnit.CharacterFormat) > 0)
                {
                    int end = range.EndPosition;
                    range.GetText(Microsoft.UI.Text.TextGetOptions.None, out string runText);
                    runText = runText.TrimEnd('\r', '\n');
                    var paraRange = reb.Document.GetRange(range.StartPosition, range.StartPosition);
                    paraRange.Expand(Microsoft.UI.Text.TextRangeUnit.Paragraph);
                    var pf = paraRange.ParagraphFormat;
                    if (pf != null)
                    {
                        if (pf.ListType != Microsoft.UI.Text.MarkerType.None)
                        {
                            items.Add(new Dictionary<string, string>
                            {
                                ["element"] = elemName,
                                ["font"] = "__unverified_rich_decoration__",
                                ["text"] = "ListMarker",
                            });
                        }
                        if (runText.Contains('\t') && pf.TabCount > 0)
                        {
                            bool foundNonSpaceLeader = false;
                            for (int ci = 0; ci < runText.Length && !foundNonSpaceLeader; ci++)
                            {
                                if (runText[ci] != '\t') continue;
                                var tabRange = reb.Document.GetRange(range.StartPosition + ci, range.StartPosition + ci);
                                tabRange.GetPoint(
                                    Microsoft.UI.Text.HorizontalCharacterAlignment.Left,
                                    Microsoft.UI.Text.VerticalCharacterAlignment.Top,
                                    Microsoft.UI.Text.PointOptions.ClientCoordinates,
                                    out var tabPt);
                                var paraStartRange = reb.Document.GetRange(paraRange.StartPosition, paraRange.StartPosition);
                                paraStartRange.GetPoint(
                                    Microsoft.UI.Text.HorizontalCharacterAlignment.Left,
                                    Microsoft.UI.Text.VerticalCharacterAlignment.Top,
                                    Microsoft.UI.Text.PointOptions.ClientCoordinates,
                                    out var lineStartPt);
                                double tabXPt = Math.Abs(tabPt.X - lineStartPt.X) * 72.0 / 96.0;
                                float bestPos = float.MaxValue;
                                var bestLeader = Microsoft.UI.Text.TabLeader.Spaces;
                                for (int ti = 0; ti < pf.TabCount; ti++)
                                {
                                    pf.GetTab(ti, out float stopPos, out _, out var leader);
                                    if (stopPos > tabXPt && stopPos < bestPos)
                                    {
                                        bestPos = stopPos;
                                        bestLeader = leader;
                                    }
                                }
                                if (bestPos < float.MaxValue && bestLeader != Microsoft.UI.Text.TabLeader.Spaces)
                                {
                                    foundNonSpaceLeader = true;
                                }
                            }
                            if (foundNonSpaceLeader)
                            {
                                items.Add(new Dictionary<string, string>
                                {
                                    ["element"] = elemName,
                                    ["font"] = "__unverified_rich_decoration__",
                                    ["text"] = "TabLeader",
                                });
                            }
                        }
                    }
                    if (runText.Contains('\uFFFC'))
                    {
                        items.Add(new Dictionary<string, string>
                        {
                            ["element"] = elemName,
                            ["font"] = "__unverified_rich_decoration__",
                            ["text"] = "\uFFFC",
                        });
                    }
                    if (!string.IsNullOrEmpty(runText))
                    {
                        string runFont = range.CharacterFormat?.Name ?? "";
                        if (string.IsNullOrEmpty(runFont)) runFont = fallbackFont;
                        string emitText = runText;
                        if (range.CharacterFormat != null
                            && (range.CharacterFormat.AllCaps == Microsoft.UI.Text.FormatEffect.On
                                || range.CharacterFormat.SmallCaps == Microsoft.UI.Text.FormatEffect.On))
                        {
                            emitText = runText.ToUpperInvariant();
                        }
                        items.Add(new Dictionary<string, string>
                        {
                            ["element"] = elemName,
                            ["font"] = runFont,
                            ["text"] = emitText,
                        });
                    }
                    if (end <= pos) break;
                    pos = end;
                    range.SetRange(pos, pos);
                }
            }
            else if (obj is PasswordBox pbox)
            {
                if (!string.IsNullOrEmpty(pbox.Password))
                {
                    string shown = pbox.PasswordRevealMode == PasswordRevealMode.Visible
                        ? pbox.Password
                        : (string.IsNullOrEmpty(pbox.PasswordChar) ? "\u25CF" : pbox.PasswordChar);
                    items.Add(new Dictionary<string, string>
                    {
                        ["element"] = string.IsNullOrEmpty(pbox.Name) ? "PasswordBox" : $"PasswordBox:{pbox.Name}",
                        ["font"] = pbox.FontFamily?.Source ?? "",
                        ["text"] = shown,
                    });
                }
            }
            else if (obj is FontIcon fi && !string.IsNullOrEmpty(fi.Glyph))
            {
                items.Add(new Dictionary<string, string>
                {
                    ["element"] = string.IsNullOrEmpty(fi.Name) ? "FontIcon" : $"FontIcon:{fi.Name}",
                    ["font"] = fi.FontFamily?.Source ?? "",
                    ["text"] = fi.Glyph,
                });
            }
            else if (obj is Image img && img.Source != null)
            {
                items.Add(new Dictionary<string, string>
                {
                    ["element"] = string.IsNullOrEmpty(img.Name) ? "Image" : $"Image:{img.Name}",
                    ["font"] = "__unverified_image__",
                    ["text"] = "Image",
                });
            }
            else if (obj is BitmapIcon bi && bi.UriSource != null)
            {
                items.Add(new Dictionary<string, string>
                {
                    ["element"] = string.IsNullOrEmpty(bi.Name) ? "BitmapIcon" : $"BitmapIcon:{bi.Name}",
                    ["font"] = "__unverified_image__",
                    ["text"] = "BitmapIcon",
                });
            }
            int count = VisualTreeHelper.GetChildrenCount(obj);
            for (int i = 0; i < count; i++)
            {
                Walk(VisualTreeHelper.GetChild(obj, i));
            }
        }
        Walk(root);
        return items;
    }

    private static SvgImageSource? captionIcon, searchIcon;

    private static async Task<SvgImageSource> LoadCaptionIcon(string name, double scale, bool dark)
    {
        string file = name + (scale * 16 > 18 ? ".20.svg" : ".svg");
        using var source = typeof(App).Assembly.GetManifestResourceStream(file) ?? throw new FileNotFoundException(file);
        using var reader = new StreamReader(source);
        var xml = reader.ReadToEnd().Replace("currentColor", dark ? "white" : "black");
        using var bytes = new MemoryStream(System.Text.Encoding.UTF8.GetBytes(xml));
        var image = new SvgImageSource { RasterizePixelWidth = (int)Math.Round(16 * scale) };
        var status = await image.SetSourceAsync(bytes.AsRandomAccessStream());
        if (status != SvgImageSourceLoadStatus.Success) throw new InvalidOperationException(file + ": " + status);
        return image;
    }

    private static async Task RunCases(Window window, Grid canvas, string folder, string? casesPath, Color? contrastGround = null)
    {
        double hostDpi = canvas.XamlRoot.RasterizationScale;
        var specs = LoadCases(casesPath);
        var results = new List<object>();

        foreach (var spec in specs)
        {
            string themeName = string.IsNullOrEmpty(spec.Theme) ? "Dark" : spec.Theme;
            var theme = ParseEnum<ElementTheme>(spec.Id, "theme", themeName);
            if (double.IsNaN(spec.Scale) || double.IsInfinity(spec.Scale) || spec.Scale <= 0)
            {
                throw new InvalidOperationException($"{spec.Id}.scale: scale must be positive (got {spec.Scale})");
            }
            double scale = spec.Scale;
            bool nativeScaleMatch = Math.Abs(hostDpi - scale) < 1e-6;
            if (!nativeScaleMatch && Math.Abs(hostDpi - 1.0) > 1e-6)
            {
                throw new InvalidOperationException(
                    $"{spec.Id}: host display scale {hostDpi} matches neither 1.0 nor requested case scale {scale}"
                );
            }
            string flowDirName = string.IsNullOrEmpty(spec.FlowDirection) ? "LeftToRight" : spec.FlowDirection;
            var flowDir = ParseEnum<FlowDirection>(spec.Id, "flow_direction", flowDirName);
            if (spec.Control == "ContentDialog")
            {
                results.Add(await CaptureDialog(window, canvas, folder, spec, theme, flowDir, contrastGround));
                continue;
            }
            if (spec.Control == "MenuFlyout")
            {
                results.Add(await CaptureMenu(window, canvas, folder, spec, theme, flowDir));
                continue;
            }
            // Measure caption parts from the physical left edge. CreateElement
            // applies the requested flow to the bar itself.
            var frameFlow = spec.Control == "TitleBar" ? FlowDirection.LeftToRight : flowDir;
            int logicalW = spec.Frame.Width;
            int logicalH = spec.Frame.Height;
            int pixelW = (int)Math.Round(logicalW * scale);
            int pixelH = (int)Math.Round(logicalH * scale);

            Color ground = !string.IsNullOrEmpty(spec.Frame.Background)
                ? ParseColor(spec.Id, "frame.background", spec.Frame.Background)
                : (theme == ElementTheme.Dark ? Color.FromArgb(255, 32, 32, 32) : Color.FromArgb(255, 243, 243, 243));

            if (contrastGround.HasValue) ground = contrastGround.Value;
            if (spec.Control == "TitleBar")
            {
                bool dark = theme == ElementTheme.Dark || (theme == ElementTheme.Default && canvas.ActualTheme == ElementTheme.Dark);
                captionIcon = await LoadCaptionIcon("Calculator", scale, dark);
                searchIcon = await LoadCaptionIcon("Search", scale, dark);
            }
            bool isProbe = string.Equals(spec.CaseGroup, "probe", StringComparison.Ordinal);
            // When hostDpi matches spec.Scale (native-dpi), render innerFrame directly at logicalW x logicalH so
            // WinUI measures and rounds layout natively at that DPI. Otherwise (hostDpi == 1.0 and scale != 1.0),
            // wrap non-probe controls in a Viewbox sized to pixelW x pixelH (viewbox-vector) and record scale_mode.
            string scaleMode;
            FrameworkElement element;
            Grid innerFrame;
            FrameworkElement captureTarget;
            var pendingStates = new List<(CaseSpec Spec, FrameworkElement Element)>();
            if (isProbe || spec.LayoutAtScale)
            {
                if (isProbe)
                {
                    scaleMode = nativeScaleMatch ? "native-dpi" : "probe-dip";
                }
                else
                {
                    scaleMode = nativeScaleMatch ? (Math.Abs(scale - 1.0) < 1e-6 ? "native-1x" : "native-dpi") : "scaled-inputs";
                }
                double propScale = nativeScaleMatch ? 1.0 : scale;
                element = CreateElement(spec, propScale, pendingStates);
                innerFrame = new Grid
                {
                    Width = nativeScaleMatch ? logicalW : pixelW,
                    Height = nativeScaleMatch ? logicalH : pixelH,
                    RequestedTheme = theme,
                    FlowDirection = frameFlow,
                    Background = new SolidColorBrush(ground),
                    Children = { element },
                };
                captureTarget = innerFrame;
            }
            else if (nativeScaleMatch || spec.Control == "TitleBar")
            {
                // A scaled Viewbox wider than the client is clipped by the root.
                // Keep the caption at its full logical width and have WinUI
                // rasterize it directly into the requested pixel dimensions.
                scaleMode = !nativeScaleMatch ? "render-target" : Math.Abs(scale - 1.0) < 1e-6 ? "native-1x" : "native-dpi";
                element = CreateElement(spec, 1.0, pendingStates);
                innerFrame = new Grid
                {
                    Width = logicalW,
                    Height = logicalH,
                    RequestedTheme = theme,
                    FlowDirection = frameFlow,
                    Background = new SolidColorBrush(ground),
                    Children = { element },
                };
                captureTarget = innerFrame;
            }
            else
            {
                scaleMode = "viewbox-vector";
                element = CreateElement(spec, 1.0, pendingStates);
                innerFrame = new Grid
                {
                    Width = logicalW,
                    Height = logicalH,
                    RequestedTheme = theme,
                    FlowDirection = frameFlow,
                    Background = new SolidColorBrush(ground),
                    Children = { element },
                };
                captureTarget = new Viewbox
                {
                    Width = pixelW,
                    Height = pixelH,
                    Stretch = Stretch.Fill,
                    Child = innerFrame,
                };
            }

            canvas.Children.Clear();
            canvas.Children.Add(captureTarget);
            bool hostedCaption = element is TitleBar && spec.Script?.Any(step =>
                step.Action is "caption_alt_left" or "caption_alt_space" or "caption_right_click") == true;
            if (hostedCaption)
            {
                if (!nativeScaleMatch) throw new InvalidOperationException("Hosted caption requires native scale");
                captureTarget.VerticalAlignment = VerticalAlignment.Top;
                captureTarget.HorizontalAlignment = HorizontalAlignment.Left;
                canvas.Background = new SolidColorBrush(ground);
                window.ExtendsContentIntoTitleBar = true;
                window.SetTitleBar(element);
                await Task.Delay(150);
                // ResizeClient assumes the default top inset even for a custom
                // frame. Size by the current measured non-client dimensions.
                var outer = window.AppWindow.Size;
                var client = window.AppWindow.ClientSize;
                window.AppWindow.Resize(new Windows.Graphics.SizeInt32(
                    logicalW + outer.Width - client.Width, 452 + outer.Height - client.Height));
            }
            await Task.Delay(80);

            bool storyboardAwaited = false;
            foreach (var (stSpec, stEl) in pendingStates)
            {
                if (stEl is not Control ctrl)
                {
                    throw new InvalidOperationException($"{stSpec.Id}.state: '{stSpec.Control}' is not a Control and has no visual states");
                }
                if (ctrl is TitleBar bar && stSpec.State!.EndsWith("Deactivated", StringComparison.Ordinal))
                {
                    // TitleBar.cpp changes every visible group together on deactivation.
                    foreach (var (part, visible) in new[] {
                        ("BackButton", bar.IsBackButtonVisible), ("PaneToggleButton", bar.IsPaneToggleButtonVisible),
                        ("Icon", bar.IconSource != null), ("LeftHeader", bar.LeftHeader != null),
                        ("TitleText", !string.IsNullOrEmpty(bar.Title)), ("SubtitleText", !string.IsNullOrEmpty(bar.Subtitle)),
                        ("Content", bar.Content != null), ("RightHeader", bar.RightHeader != null) })
                    {
                        if (visible && part + "Deactivated" != stSpec.State &&
                            !VisualStateManager.GoToState(bar, part + "Deactivated", false))
                            throw new InvalidOperationException($"Missing {part} deactivation state");
                    }
                }
                bool awaited = await ApplyVisualStateAsync(stSpec.Id, ctrl, stSpec.State!, stSpec.UseTransitions, stSpec.StoryboardTimeoutMs);
                if (ReferenceEquals(stEl, element))
                {
                    storyboardAwaited = awaited;
                }
            }

            if (element is TitleBar caption)
            {
                ApplyCaptionFont(caption, caption.FontFamily);
                caption.UpdateLayout();
            }
            // Capture the idle frame on both hosts before moving focus into Search.
            // Pair the SDK idle render with automation before the script moves focus.
            var idleCaption = hostedCaption ? Dump.DumpAutomation(innerFrame, element, 1.0, 1.0) : null;
            if (idleCaption != null) await ReadCaptionProviders(window, idleCaption);
            var captionFrame = hostedCaption ? await CaptureCaptionAsync(window, (TitleBar)element, folder, spec.Id) : null;
            ScriptResultDto? scriptResult = null;
            if (spec.Script != null && spec.Script.Count > 0)
            {
                scriptResult = await Script.RunAsync(window, element, spec.Script);
            }

            var (pixels, width, height) = scaleMode == "render-target"
                ? await CaptureSettledAsync(captureTarget, spec.Id, pixelW, pixelH)
                : await CaptureSettledAsync(captureTarget, spec.Id);
            string file = $"{spec.Id}.bgra";
            File.WriteAllBytes(Path.Combine(folder, file), pixels);

            // Always dump element rectangles and automation tree per case (section contract).
            double dumpLayoutScale = ((isProbe || spec.LayoutAtScale) && !nativeScaleMatch) ? scale : 1.0;
            double dumpAutoLogicalScale = nativeScaleMatch || scaleMode == "render-target" ? 1.0 : scale;
            LayoutNode layoutDump = Dump.DumpLayout(innerFrame, dumpLayoutScale, includeDesiredSize: spec.LayoutAtScale, includeTextLines: spec.DumpTextLines);
            AutomationNode automationDump = Dump.DumpAutomation(innerFrame, element, dumpAutoLogicalScale, dumpLayoutScale);
            if (element is TitleBar) await ReadCaptionProviders(window, automationDump);

            var entry = new Dictionary<string, object?>
            {
                ["id"] = spec.Id,
                ["control"] = spec.CaseGroup ?? spec.Control,
                ["xaml_control"] = spec.Control,
                ["theme"] = themeName,
                ["scale"] = scale,
                ["host_rasterization_scale"] = hostDpi,
                ["effective_rasterization_scale"] = hostDpi,
                ["scale_mode"] = scaleMode,
                ["flow_direction"] = flowDirName,
                ["logical_width"] = logicalW,
                ["logical_height"] = logicalH,
                ["file"] = file,
                ["width"] = width,
                ["height"] = height,
            };
            if (spec.LayoutAtScale)
            {
                entry["layout_scale"] = scale;
                entry["layout_capture_mode"] = scaleMode;
            }
            if (!string.IsNullOrEmpty(spec.State))
            {
                entry["state"] = spec.State;
                entry["storyboard_awaited"] = storyboardAwaited;
            }
            if (element is Microsoft.UI.Xaml.Controls.Primitives.Selector sel && sel.SelectedIndex >= 0)
            {
                entry["selected_index"] = sel.SelectedIndex;
                entry["selected_item"] = sel.SelectedItem?.ToString();
            }
            if (element is Microsoft.UI.Xaml.Controls.Primitives.ToggleButton tbEl)
            {
                entry["is_checked"] = tbEl.IsChecked;
            }
            if (element is Microsoft.UI.Xaml.Controls.Primitives.RangeBase rbEl)
            {
                entry["range_value"] = rbEl.Value;
            }
            if (element is Slider slEl)
            {
                entry["orientation"] = slEl.Orientation.ToString();
            }
            if (element is ComboBox cbEl)
            {
                if (!string.IsNullOrEmpty(cbEl.PlaceholderText)) entry["placeholder_text"] = cbEl.PlaceholderText;
                if (cbEl.Header != null) entry["header"] = cbEl.Header.ToString();
            }
            if (isProbe)
            {
                entry["name"] = spec.Id;
                if (spec.ProbeBox != null && spec.ProbeBox.Length == 2)
                {
                    entry["box_width"] = spec.ProbeBox[0];
                    entry["box_height"] = spec.ProbeBox[1];
                }
                if (spec.ProbeRadii != null) entry["radii"] = spec.ProbeRadii;
            }
            if (element is TitleBar)
            {
                entry["left_inset"] = window.AppWindow.TitleBar.LeftInset;
                entry["right_inset"] = window.AppWindow.TitleBar.RightInset;
            }
            if (layoutDump != null) entry["layout"] = layoutDump;
            if (automationDump != null) entry["automation"] = automationDump;
            var renderedText = CollectRenderedText(innerFrame);
            entry["rendered_text"] = renderedText;
            if (element is RichEditBox)
            {
                entry["rich_tabs_verified"] = !renderedText.Exists(r => r.TryGetValue("font", out var rf) && rf == "__unverified_rich_decoration__");
            }
            if (scriptResult != null) entry["script_log"] = scriptResult;
            if (string.Equals(spec.CaseGroup, "theme_transitions", StringComparison.Ordinal))
            {
                entry["theme_transitions"] = await ProbeThemeTransitionsAsync(innerFrame);
            }
            if (string.Equals(spec.CaseGroup, "theme_live_mutate", StringComparison.Ordinal))
            {
                entry["theme_live_mutate"] = await ProbeLiveThemeChangesAsync(innerFrame, folder, spec.Id);
            }
            if (string.Equals(spec.CaseGroup, "high_contrast_live_presets", StringComparison.Ordinal))
            {
                entry["high_contrast_live_presets"] = await ProbeHighContrastPresetsAsync(innerFrame, folder, spec.Id);
            }
            if (string.Equals(spec.CaseGroup, "accent_corpus_live", StringComparison.Ordinal))
            {
                entry["accent_corpus_live"] = ProbeAccentCorpus(folder, spec.Id);
            }
            if (string.Equals(spec.CaseGroup, "text_breaks_live_batch", StringComparison.Ordinal))
            {
                entry["text_breaks_live_batch"] = await ProbeTextBreaksBatchAsync(window, innerFrame, spec);
            }
            if (string.Equals(spec.CaseGroup, "paragraph_live_batch", StringComparison.Ordinal))
            {
                entry["paragraph_live_batch"] = await ProbeParagraphBatchAsync(window, innerFrame, spec);
            }
            if (string.Equals(spec.CaseGroup, "caret_live_batch", StringComparison.Ordinal))
            {
                entry["caret_live_batch"] = await ProbeCaretBatchAsync(window, innerFrame, spec);
            }
            if (string.Equals(spec.CaseGroup, "standard_commands_probe", StringComparison.Ordinal))
            {
                entry["standard_commands_probe"] = ProbeStandardCommands();
            }
            if (string.Equals(spec.CaseGroup, "gesture_live_batch", StringComparison.Ordinal))
            {
                entry["gesture_live_batch"] = await ProbeGestureBatchAsync(window, innerFrame);
            }
            if (string.Equals(spec.CaseGroup, "automation_peers", StringComparison.Ordinal))
            {
                entry["automation_peers"] = await ProbeAutomationPeersAsync(innerFrame);
            }
            if (string.Equals(spec.CaseGroup, "popup_flyout", StringComparison.Ordinal))
            {
                entry["popup_flyout"] = await ProbePopupFlyoutAsync(innerFrame);
            }
            if (hostedCaption)
            {
                entry["caption"] = captionFrame;
                entry["idle_automation"] = idleCaption;
                window.SetTitleBar(null);
                window.ExtendsContentIntoTitleBar = false;
                canvas.Background = null;
            }
            results.Add(entry);
        }

        var settings = new UISettings();
        var accents = new Dictionary<string, string>();
        foreach (var type in new[]
                 {
                     UIColorType.Accent, UIColorType.AccentLight1, UIColorType.AccentLight2, UIColorType.AccentLight3,
                     UIColorType.AccentDark1, UIColorType.AccentDark2, UIColorType.AccentDark3
                 })
        {
            var c = settings.GetColorValue(type);
            accents[type.ToString()] = $"{c.A:X2}{c.R:X2}{c.G:X2}{c.B:X2}";
        }

        var installedFonts = new SortedSet<string>(StringComparer.OrdinalIgnoreCase);
        var installedFontRanges = new Dictionary<string, List<int[]>>(StringComparer.OrdinalIgnoreCase);
        var permittedFamilies = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
        {
            "inter", "jetbrains mono", "ibm plex sans", "ibm plex mono",
            "dejavu sans", "dejavu sans mono", "liberation sans", "liberation mono",
            "noto sans", "noto mono", "barlow",
        };
        var fontFiles = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        string winFontsDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Fonts");
        // Only scan font files registered in Windows Fonts registry keys (HKLM/HKCU); never trust unregistered stray files on disk.
        foreach (var rootKey in new[] { Microsoft.Win32.Registry.LocalMachine, Microsoft.Win32.Registry.CurrentUser })
        {
            using var fk = rootKey.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion\Fonts");
            if (fk == null) continue;
            foreach (var vname in fk.GetValueNames())
            {
                string rawVal = fk.GetValue(vname)?.ToString() ?? "";
                if (string.IsNullOrEmpty(rawVal)) continue;
                string full = Path.IsPathRooted(rawVal) ? rawVal : Path.Combine(winFontsDir, rawVal);
                if (File.Exists(full)) fontFiles.Add(full);
            }
        }
        foreach (var fp in fontFiles)
        {
            foreach (var (famNames, faceRanges) in ReadFontFileFaces(fp, permittedFamilies))
            {
                foreach (var fam in famNames)
                {
                    string clean = fam.Trim().ToLowerInvariant();
                    if (string.IsNullOrEmpty(clean)) continue;
                    installedFonts.Add(clean);
                    if (permittedFamilies.Contains(clean))
                    {
                        installedFontRanges[clean] = installedFontRanges.TryGetValue(clean, out var prev)
                            ? IntersectRanges(prev, faceRanges)
                            : faceRanges;
                    }
                }
            }
        }

        var a11y = new AccessibilitySettings();
        var manifest = new
        {
            scale = canvas.XamlRoot.RasterizationScale,
            accents,
            high_contrast = a11y.HighContrast,
            high_contrast_scheme = a11y.HighContrastScheme ?? "",
            installed_fonts = installedFonts.ToArray(),
            installed_font_ranges = installedFontRanges,
            cases = results,
        };
        File.WriteAllText(
            Path.Combine(folder, "cases.json"),
            JsonSerializer.Serialize(manifest, new JsonSerializerOptions { WriteIndented = true }));
    }

    private static async Task<Dictionary<string, object?>> ProbeThemeTransitionsAsync(Grid host)
    {
        var ent = new EntranceThemeTransition();
        var pop = new PopupThemeTransition();
        var cnt = new ContentThemeTransition();
        var rep = new RepositionThemeTransition();
        var nav = new NavigationThemeTransition();

        var defaults = new Dictionary<string, object?>
        {
            ["entrance_from_h"] = ent.FromHorizontalOffset,
            ["entrance_from_v"] = ent.FromVerticalOffset,
            ["entrance_stagger"] = ent.IsStaggeringEnabled,
            ["popup_from_h"] = pop.FromHorizontalOffset,
            ["popup_from_v"] = pop.FromVerticalOffset,
            ["content_h"] = cnt.HorizontalOffset,
            ["content_v"] = cnt.VerticalOffset,
            ["reposition_stagger"] = rep.IsStaggeringEnabled,
            ["nav_default_info_null"] = nav.DefaultNavigationTransitionInfo == null,
        };

        var tracks = new Dictionary<string, List<Dictionary<string, object>>>();

        Task<List<Dictionary<string, object>>> SampleTrackAsync(
            int delayMs, int moveMs, int opMs, double fx, double fy, double ty, double fs, double ts, double fo, double to,
            Windows.Foundation.Point moveP1, Windows.Foundation.Point moveP2,
            Windows.Foundation.Point opP1, Windows.Foundation.Point opP2,
            bool opSpline, bool discreteOpAtEnd, int[] times)
        {
            var probe = new Border
            {
                Width = 40,
                Height = 20,
                Background = new SolidColorBrush(Colors.CornflowerBlue),
                RenderTransform = new CompositeTransform { TranslateX = fx, TranslateY = fy, ScaleX = fs },
                Opacity = fo,
            };
            host.Children.Add(probe);
            probe.UpdateLayout();

            var sb = new Storyboard();
            void AddSpline(string prop, double fromV, double toV, int startMs, int durMs, Windows.Foundation.Point p1, Windows.Foundation.Point p2)
            {
                var anim = new DoubleAnimationUsingKeyFrames { EnableDependentAnimation = true };
                anim.KeyFrames.Add(new DiscreteDoubleKeyFrame { KeyTime = KeyTime.FromTimeSpan(TimeSpan.Zero), Value = fromV });
                if (startMs > 0)
                {
                    anim.KeyFrames.Add(new DiscreteDoubleKeyFrame { KeyTime = KeyTime.FromTimeSpan(TimeSpan.FromMilliseconds(startMs)), Value = fromV });
                }
                anim.KeyFrames.Add(new SplineDoubleKeyFrame
                {
                    KeyTime = KeyTime.FromTimeSpan(TimeSpan.FromMilliseconds(startMs + durMs)),
                    Value = toV,
                    KeySpline = new KeySpline { ControlPoint1 = p1, ControlPoint2 = p2 },
                });
                Storyboard.SetTarget(anim, probe);
                Storyboard.SetTargetProperty(anim, prop);
                sb.Children.Add(anim);
            }
            if (moveMs > 0)
            {
                AddSpline("(UIElement.RenderTransform).(CompositeTransform.TranslateX)", fx, 0.0, delayMs, moveMs, moveP1, moveP2);
                AddSpline("(UIElement.RenderTransform).(CompositeTransform.TranslateY)", fy, ty, delayMs, moveMs, moveP1, moveP2);
                AddSpline("(UIElement.RenderTransform).(CompositeTransform.ScaleX)", fs, ts, delayMs, moveMs, moveP1, moveP2);
            }
            if (discreteOpAtEnd)
            {
                var anim = new DoubleAnimationUsingKeyFrames { EnableDependentAnimation = true };
                anim.KeyFrames.Add(new DiscreteDoubleKeyFrame { KeyTime = KeyTime.FromTimeSpan(TimeSpan.Zero), Value = fo });
                anim.KeyFrames.Add(new DiscreteDoubleKeyFrame { KeyTime = KeyTime.FromTimeSpan(TimeSpan.FromMilliseconds(delayMs + Math.Max(moveMs, opMs))), Value = to });
                Storyboard.SetTarget(anim, probe);
                Storyboard.SetTargetProperty(anim, "Opacity");
                sb.Children.Add(anim);
            }
            else if (opMs > 0)
            {
                if (opSpline)
                {
                    AddSpline("Opacity", fo, to, delayMs, opMs, opP1, opP2);
                }
                else
                {
                    var oanim = new DoubleAnimation
                    {
                        From = fo,
                        To = to,
                        BeginTime = TimeSpan.FromMilliseconds(delayMs),
                        Duration = new Duration(TimeSpan.FromMilliseconds(opMs)),
                        EnableDependentAnimation = true,
                    };
                    Storyboard.SetTarget(oanim, probe);
                    Storyboard.SetTargetProperty(oanim, "Opacity");
                    sb.Children.Add(oanim);
                }
            }
            else if (fo != to)
            {
                var anim = new DoubleAnimationUsingKeyFrames { EnableDependentAnimation = true };
                anim.KeyFrames.Add(new DiscreteDoubleKeyFrame { KeyTime = KeyTime.FromTimeSpan(TimeSpan.Zero), Value = fo });
                anim.KeyFrames.Add(new DiscreteDoubleKeyFrame { KeyTime = KeyTime.FromTimeSpan(TimeSpan.FromMilliseconds(delayMs)), Value = to });
                Storyboard.SetTarget(anim, probe);
                Storyboard.SetTargetProperty(anim, "Opacity");
                sb.Children.Add(anim);
            }
            sb.Begin();
            sb.Pause();
            var rows = new List<Dictionary<string, object>>();
            var ct = (CompositeTransform)probe.RenderTransform;
            foreach (int dt in times)
            {
                sb.SeekAlignedToLastTick(TimeSpan.FromMilliseconds(dt));
                probe.UpdateLayout();
                rows.Add(new Dictionary<string, object>
                {
                    ["dt"] = dt,
                    ["tx"] = ct.TranslateX,
                    ["ty"] = ct.TranslateY,
                    ["scale"] = ct.ScaleX,
                    ["opacity"] = probe.Opacity,
                });
            }
            sb.Stop();
            host.Children.Remove(probe);
            return Task.FromResult(rows);
        }

        var pvl1 = new Windows.Foundation.Point(0.1, 0.9);
        var pvl2 = new Windows.Foundation.Point(0.2, 1.0);
        var drillOut1 = new Windows.Foundation.Point(0.12, 0.0);
        var drillOut2 = new Windows.Foundation.Point(0.0, 1.0);
        var dop1 = new Windows.Foundation.Point(0.17, 0.17);
        var dop2 = new Windows.Foundation.Point(0.0, 1.0);
        var navOut1 = new Windows.Foundation.Point(0.7, 0.0);
        var navOut2 = new Windows.Foundation.Point(1.0, 0.5);
        var lin1 = new Windows.Foundation.Point(0.0, 0.0);
        var lin2 = new Windows.Foundation.Point(1.0, 1.0);
        tracks["entrance"] = await SampleTrackAsync(0, 367, 167, 0, ent.FromVerticalOffset, 0.0, 1.0, 1.0, 0.0, 1.0, pvl1, pvl2, lin1, lin2, false, false, new[] { 0, 20, 40, 80, 120, 167, 220, 280, 330, 367 });
        tracks["popup_open"] = await SampleTrackAsync(0, 167, 83, 0, pop.FromVerticalOffset, 0.0, 1.0, 1.0, 0.0, 1.0, pvl1, pvl2, lin1, lin2, false, false, new[] { 0, 15, 30, 45, 60, 83, 105, 130, 150, 167 });
        tracks["reposition"] = await SampleTrackAsync(0, 367, 0, 80.0, -40.0, 0.0, 1.0, 1.0, 1.0, 1.0, pvl1, pvl2, lin1, lin2, false, false, new[] { 0, 40, 80, 120, 160, 200, 240, 280, 320, 367 });
        tracks["drill_in"] = await SampleTrackAsync(0, 783, 333, 0, 0, 0.0, 0.94, 1.0, 0.0, 1.0, pvl1, pvl2, dop1, dop2, true, false, new[] { 0, 40, 80, 167, 250, 333, 450, 580, 700, 783 });
        tracks["drill_out"] = await SampleTrackAsync(0, 333, 333, 0, 0, 0.0, 1.06, 1.0, 0.0, 1.0, drillOut1, drillOut2, dop1, dop2, true, false, new[] { 0, 33, 66, 100, 133, 167, 200, 240, 290, 333 });
        tracks["drill_in_away"] = await SampleTrackAsync(0, 100, 100, 0, 0, 0.0, 1.0, 1.04, 1.0, 0.0, pvl1, pvl2, dop1, dop2, true, false, new[] { 0, 10, 20, 30, 40, 50, 60, 75, 90, 100 });
        tracks["drill_out_away"] = await SampleTrackAsync(0, 100, 100, 0, 0, 0.0, 1.0, 0.96, 1.0, 0.0, pvl1, pvl2, dop1, dop2, true, false, new[] { 0, 10, 20, 30, 40, 50, 60, 75, 90, 100 });
        tracks["nav_entrance_to"] = await SampleTrackAsync(150, 300, 0, 0, 140.0, 0.0, 1.0, 1.0, 0.0, 1.0, pvl1, pvl2, lin1, lin2, false, false, new[] { 0, 75, 150, 180, 210, 250, 300, 350, 400, 450 });
        tracks["nav_entrance_away"] = await SampleTrackAsync(0, 0, 150, 0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.0, navOut1, navOut2, navOut1, navOut2, true, false, new[] { 0, 15, 30, 45, 60, 75, 95, 115, 135, 150 });
        tracks["nav_entrance_back_away"] = await SampleTrackAsync(0, 150, 0, 0, 0.0, 140.0, 1.0, 1.0, 1.0, 0.0, navOut1, navOut2, lin1, lin2, false, true, new[] { 0, 15, 30, 45, 60, 75, 95, 115, 135, 150 });

        return new Dictionary<string, object?>
        {
            ["defaults"] = defaults,
            ["tracks"] = tracks,
        };
    }

    private static async Task<Dictionary<string, object?>> ProbeLiveThemeChangesAsync(Grid host, string folder, string caseId)
    {
        var rootCanvas = new Canvas { Width = 280, Height = 208, Background = new SolidColorBrush(Color.FromArgb(255, 32, 32, 32)) };
        var panelA = new Border { Width = 264, Height = 92, RequestedTheme = ElementTheme.Default };
        var panelB = new Border { Width = 264, Height = 92, RequestedTheme = ElementTheme.Default };
        Canvas.SetLeft(panelA, 8);
        Canvas.SetTop(panelA, 8);
        Canvas.SetLeft(panelB, 8);
        Canvas.SetTop(panelB, 108);

        var gridA = new Canvas { Width = 264, Height = 92 };
        var gridB = new Canvas { Width = 264, Height = 92 };
        panelA.Child = gridA;
        panelB.Child = gridB;

        Style? accentStyle = Current.Resources.TryGetValue("AccentButtonStyle", out object? aObj) ? aObj as Style : null;
        Style? subtleStyle = Current.Resources.TryGetValue("SubtleButtonStyle", out object? sObj) ? sObj as Style : null;
        string[] states = { "Normal", "PointerOver", "Pressed", "Disabled" };

        var allButtons = new List<(Button btn, string state)>();
        void PopulatePanel(Canvas panelGrid)
        {
            for (int row = 0; row < 3; row++)
            {
                for (int col = 0; col < 4; col++)
                {
                    var b = new Button
                    {
                        Width = 60,
                        Height = 24,
                        Content = "",
                        IsTabStop = false,
                        Padding = new Thickness(0),
                        IsEnabled = (col != 3),
                    };
                    if (row == 1 && accentStyle != null) b.Style = accentStyle;
                    else if (row == 2 && subtleStyle != null) b.Style = subtleStyle;
                    Canvas.SetLeft(b, 4 + col * 64);
                    Canvas.SetTop(b, 4 + row * 28);
                    panelGrid.Children.Add(b);
                    allButtons.Add((b, states[col]));
                }
            }
        }
        PopulatePanel(gridA);
        PopulatePanel(gridB);
        rootCanvas.Children.Add(panelA);
        rootCanvas.Children.Add(panelB);
        host.Children.Add(rootCanvas);

        async Task ApplyStatesAsync()
        {
            rootCanvas.UpdateLayout();
            await Task.Delay(60);
            foreach (var (btn, st) in allButtons)
            {
                if (st != "Disabled")
                {
                    VisualStateManager.GoToState(btn, st, false);
                }
            }
            rootCanvas.UpdateLayout();
            await Task.Delay(60);
        }

        string beforeFile = $"{caseId}-before.bgra";
        string duringFile = $"{caseId}-during.bgra";
        string afterFile = $"{caseId}-after.bgra";
        int w = 0, h = 0;
        bool restored = false;

        try
        {
            await ApplyStatesAsync();
            var (pixBefore, wb, hb) = await CaptureSettledAsync(rootCanvas, $"{caseId}-before");
            w = wb; h = hb;
            File.WriteAllBytes(Path.Combine(folder, beforeFile), pixBefore);

            // Mutate panelA IN PLACE on the same running tree: Light theme + red accent brush overrides.
            // Sibling panelB stays untouched (Dark + system accent).
            panelA.RequestedTheme = ElementTheme.Light;
            var redOverride = new SolidColorBrush(Color.FromArgb(255, 0xD1, 0x34, 0x38));
            panelA.Resources["AccentFillColorDefaultBrush"] = redOverride;
            panelA.Resources["AccentFillColorSecondaryBrush"] = redOverride;
            panelA.Resources["AccentFillColorTertiaryBrush"] = redOverride;
            await ApplyStatesAsync();
            var (pixDuring, _, _) = await CaptureSettledAsync(rootCanvas, $"{caseId}-during");
            File.WriteAllBytes(Path.Combine(folder, duringFile), pixDuring);
        }
        finally
        {
            panelA.RequestedTheme = ElementTheme.Default;
            panelA.Resources.Remove("AccentFillColorDefaultBrush");
            panelA.Resources.Remove("AccentFillColorSecondaryBrush");
            panelA.Resources.Remove("AccentFillColorTertiaryBrush");
            await ApplyStatesAsync();
            var (pixAfter, _, _) = await CaptureSettledAsync(rootCanvas, $"{caseId}-after");
            File.WriteAllBytes(Path.Combine(folder, afterFile), pixAfter);
            restored = true;
            host.Children.Remove(rootCanvas);
        }

        return new Dictionary<string, object?>
        {
            ["before"] = beforeFile,
            ["during"] = duringFile,
            ["after"] = afterFile,
            ["width"] = w,
            ["height"] = h,
            ["restored"] = restored,
        };
    }

    private static bool TryParseThemeRgb(string text, string key, out Color color)
    {
        color = default;
        bool inColors = false;
        foreach (string rawLine in text.Split('\n'))
        {
            string line = rawLine.Trim();
            if (line.StartsWith("[", StringComparison.Ordinal))
            {
                inColors = string.Equals(line, "[Control Panel\\Colors]", StringComparison.OrdinalIgnoreCase);
                continue;
            }
            if (!inColors || !line.StartsWith(key + "=", StringComparison.OrdinalIgnoreCase)) continue;
            string val = line.Substring(key.Length + 1).Trim();
            string[] parts = val.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 3) return false;
            static bool ParseBytePrefix(string s, out byte b)
            {
                int i = 0;
                while (i < s.Length && s[i] >= '0' && s[i] <= '9') i++;
                return byte.TryParse(s.Substring(0, i), out b);
            }
            if (ParseBytePrefix(parts[0], out byte r) &&
                ParseBytePrefix(parts[1], out byte g) &&
                ParseBytePrefix(parts[2], out byte b))
            {
                color = Color.FromArgb(255, r, g, b);
                return true;
            }
            return false;
        }
        return false;
    }

    private static async Task<Dictionary<string, object?>> ProbeHighContrastPresetsAsync(Grid host, string folder, string caseId)
    {
        const uint SPI_GETHIGHCONTRAST = 0x0042;
        const uint SPI_SETHIGHCONTRAST = 0x0043;
        const uint HCF_HIGHCONTRASTON = 0x00000001;
        const uint HCF_AVAILABLE = 0x00000002;
        const uint SPIF_SENDCHANGE = 0x0002;

        int[] colorIndices = { 5, 8, 15, 18, 13, 14, 26, 17 }; // Window, WindowText, ButtonFace, ButtonText, Highlight, HighlightText, Hotlight, GrayText
        string[] themeKeys = { "Window", "WindowText", "ButtonFace", "ButtonText", "Hilight", "HilightText", "HotTrackingColor", "GrayText" };
        string[] slotNames = { "Window", "WindowText", "ButtonFace", "ButtonText", "Highlight", "HighlightText", "Hotlight", "GrayText" };
        string[] resKeys =
        {
            "SystemColorWindowColor", "SystemColorWindowTextColor", "SystemColorButtonFaceColor", "SystemColorButtonTextColor",
            "SystemColorHighlightColor", "SystemColorHighlightTextColor", "SystemColorHotlightColor", "SystemColorGrayTextColor",
        };
        (string id, string file)[] presets =
        {
            ("hcblack", "hcblack.theme"),
            ("hcwhite", "hcwhite.theme"),
            ("hc1", "hc1.theme"),
            ("hc2", "hc2.theme"),
        };

        var origHc = new HIGHCONTRASTW { cbSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf<HIGHCONTRASTW>() };
        bool gotOrigHc = SystemParametersInfoW(SPI_GETHIGHCONTRAST, origHc.cbSize, ref origHc, 0);
        if (!gotOrigHc)
        {
            return new Dictionary<string, object?>
            {
                ["restored"] = false,
                ["error"] = "SPI_GETHIGHCONTRAST failed before mutation",
                ["presets"] = new List<Dictionary<string, object?>>(),
            };
        }
        uint[] origColors = new uint[colorIndices.Length];
        for (int i = 0; i < colorIndices.Length; i++) origColors[i] = GetSysColor(colorIndices[i]);

        string themesDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Resources", "Ease of Access Themes");
        var rootCanvas = new Canvas { Width = 280, Height = 104 };
        Style? accentStyle = Current.Resources.TryGetValue("AccentButtonStyle", out object? aObj) ? aObj as Style : null;
        Style? subtleStyle = Current.Resources.TryGetValue("SubtleButtonStyle", out object? sObj) ? sObj as Style : null;
        string[] states = { "Normal", "PointerOver", "Pressed", "Disabled" };
        var allButtons = new List<(Button btn, string state)>();
        for (int row = 0; row < 3; row++)
        {
            for (int col = 0; col < 4; col++)
            {
                var b = new Button
                {
                    Width = 60,
                    Height = 24,
                    Content = "",
                    IsTabStop = false,
                    Padding = new Thickness(0),
                    IsEnabled = (col != 3),
                };
                if (row == 1 && accentStyle != null) b.Style = accentStyle;
                else if (row == 2 && subtleStyle != null) b.Style = subtleStyle;
                Canvas.SetLeft(b, 12 + col * 64);
                Canvas.SetTop(b, 8 + row * 28);
                rootCanvas.Children.Add(b);
                allButtons.Add((b, states[col]));
            }
        }
        host.Children.Add(rootCanvas);

        var presetResults = new List<Dictionary<string, object?>>();
        bool restored = false;

        try
        {
            var hcOn = new HIGHCONTRASTW
            {
                cbSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf<HIGHCONTRASTW>(),
                dwFlags = HCF_HIGHCONTRASTON | HCF_AVAILABLE,
                lpszDefaultScheme = IntPtr.Zero,
            };
            bool hcEnabledOk = SystemParametersInfoW(SPI_SETHIGHCONTRAST, hcOn.cbSize, ref hcOn, SPIF_SENDCHANGE);
            await Task.Delay(300);

            foreach (var (pid, fileName) in presets)
            {
                string fullPath = Path.Combine(themesDir, fileName);
                bool fileFound = File.Exists(fullPath);
                var pRec = new Dictionary<string, object?>
                {
                    ["name"] = pid,
                    ["file_found"] = fileFound,
                    ["spi_enabled"] = hcEnabledOk,
                };
                if (!fileFound)
                {
                    presetResults.Add(pRec);
                    continue;
                }

                string themeText = File.ReadAllText(fullPath);
                uint[] targetRefs = new uint[colorIndices.Length];
                Color[] targetColors = new Color[colorIndices.Length];
                bool allParsed = true;
                for (int i = 0; i < themeKeys.Length; i++)
                {
                    if (!TryParseThemeRgb(themeText, themeKeys[i], out Color col))
                    {
                        allParsed = false;
                        break;
                    }
                    targetColors[i] = col;
                    targetRefs[i] = (uint)(col.R | (col.G << 8) | (col.B << 16));
                }
                pRec["parsed"] = allParsed;
                if (!allParsed)
                {
                    presetResults.Add(pRec);
                    continue;
                }

                // Transition through pure White/Black (Theme::HighContrastWhite in SystemThemingInterop.cpp:162)
                // so FrameworkTheming::OnThemeChanged sees oldTheme != GetTheme() for every preset
                // (hcblack, hcwhite, hc1 are HighContrastCustom; hc2 is HighContrastBlack) and reloads GetSysColor.
                uint[] pivotRefs = (uint[])targetRefs.Clone();
                pivotRefs[0] = 0x00FFFFFFu; // COLOR_WINDOW = pure white
                pivotRefs[1] = 0x00000000u; // COLOR_WINDOWTEXT = pure black
                SetSysColors(colorIndices.Length, colorIndices, pivotRefs);
                SendMessageTimeoutW((IntPtr)0xFFFF, 0x001A /* WM_SETTINGCHANGE */, IntPtr.Zero, "ImmersiveColorSet", 0x0002, 500, out _);
                await Task.Delay(150);

                SetSysColors(colorIndices.Length, colorIndices, targetRefs);
                SendMessageTimeoutW((IntPtr)0xFFFF, 0x001A /* WM_SETTINGCHANGE */, IntPtr.Zero, "ImmersiveColorSet", 0x0002, 500, out _);
                rootCanvas.Background = new SolidColorBrush(targetColors[0]);
                rootCanvas.UpdateLayout();
                await Task.Delay(250);
                foreach (var (btn, st) in allButtons)
                {
                    if (st != "Disabled") VisualStateManager.GoToState(btn, st, false);
                }
                rootCanvas.UpdateLayout();
                await Task.Delay(120);

                var a11yNow = new AccessibilitySettings();
                var sysCols = new Dictionary<string, string>();
                var winuiCols = new Dictionary<string, string>();
                for (int i = 0; i < slotNames.Length; i++)
                {
                    uint cr = GetSysColor(colorIndices[i]);
                    byte r = (byte)(cr & 0xFF);
                    byte g = (byte)((cr >> 8) & 0xFF);
                    byte b = (byte)((cr >> 16) & 0xFF);
                    sysCols[slotNames[i]] = $"FF{r:X2}{g:X2}{b:X2}";
                    if (Current.Resources.TryGetValue(resKeys[i], out object? rv) && rv is Color rc)
                    {
                        winuiCols[slotNames[i]] = $"{rc.A:X2}{rc.R:X2}{rc.G:X2}{rc.B:X2}";
                    }
                }

                string imgFile = $"{caseId}-{pid}.bgra";
                var (pix, pw, ph) = await CaptureSettledAsync(rootCanvas, $"{caseId}-{pid}");
                File.WriteAllBytes(Path.Combine(folder, imgFile), pix);

                pRec["high_contrast_active"] = a11yNow.HighContrast;
                pRec["system_colors"] = sysCols;
                pRec["winui_colors"] = winuiCols;
                pRec["image"] = imgFile;
                pRec["width"] = pw;
                pRec["height"] = ph;
                presetResults.Add(pRec);
            }
        }
        finally
        {
            origHc.lpszDefaultScheme = IntPtr.Zero;
            bool spiRestored = SystemParametersInfoW(SPI_SETHIGHCONTRAST, origHc.cbSize, ref origHc, SPIF_SENDCHANGE);
            bool colRestored = SetSysColors(colorIndices.Length, colorIndices, origColors);
            await Task.Delay(300);
            var afterHc = new HIGHCONTRASTW { cbSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf<HIGHCONTRASTW>() };
            bool gotAfterHc = SystemParametersInfoW(SPI_GETHIGHCONTRAST, afterHc.cbSize, ref afterHc, 0);
            bool flagsMatch = gotAfterHc && (afterHc.dwFlags == origHc.dwFlags);
            bool colorsMatch = true;
            for (int i = 0; i < colorIndices.Length; i++)
            {
                if (GetSysColor(colorIndices[i]) != origColors[i]) { colorsMatch = false; break; }
            }
            var a11yAfter = new AccessibilitySettings();
            bool origOn = (origHc.dwFlags & HCF_HIGHCONTRASTON) != 0;
            restored = spiRestored && colRestored && flagsMatch && colorsMatch && (a11yAfter.HighContrast == origOn);
            host.Children.Remove(rootCanvas);
        }

        return new Dictionary<string, object?>
        {
            ["restored"] = restored,
            ["presets"] = presetResults,
        };
    }

    private static Dictionary<string, object?> ProbeAccentCorpus(string folder, string caseId)
    {
        IntPtr HKEY_CURRENT_USER = new IntPtr(unchecked((int)0x80000001));
        const uint RRF_RT_REG_BINARY = 0x00000008u;

        int hrOrig = GetUserColorPreference(out IMMERSIVE_COLOR_PREFERENCE origPref, true);
        if (hrOrig != 0)
        {
            return new Dictionary<string, object?>
            {
                ["ok"] = false,
                ["restored"] = false,
                ["error"] = $"GetUserColorPreference failed: 0x{hrOrig:X8}",
            };
        }

        uint[] fixedCases =
        {
            0x000000u, 0xFFFFFFu, 0x808080u, 0xFF0000u,
            0x00FF00u, 0x0000FFu, 0xA94DC1u, 0x0078D7u,
        };
        uint seed = 0xACC34714u;
        var lines = new List<string>(1000);
        byte[] palBuf = new byte[32];
        byte[] prevPalBuf = new byte[32];
        bool hasPrev = false;
        uint prevRgb = 0u;
        bool ok = true;
        string? err = null;
        bool restored = false;

        try
        {
            uint initCb = (uint)prevPalBuf.Length;
            int initRc = RegGetValueW(
                HKEY_CURRENT_USER,
                "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                "AccentPalette",
                RRF_RT_REG_BINARY,
                out _,
                prevPalBuf,
                ref initCb);
            if (initRc == 0 && initCb >= 28)
            {
                hasPrev = true;
                uint origR = origPref.crAccentColor & 0xFFu;
                uint origG = (origPref.crAccentColor >> 8) & 0xFFu;
                uint origB = (origPref.crAccentColor >> 16) & 0xFFu;
                prevRgb = (origR << 16) | (origG << 8) | origB;
            }
            for (int i = 0; i < 1000; i++)
            {
                uint rgb;
                if (i < fixedCases.Length)
                {
                    rgb = fixedCases[i];
                }
                else
                {
                    seed ^= seed << 13;
                    seed ^= seed >> 17;
                    seed ^= seed << 5;
                    rgb = seed & 0x00FFFFFFu;
                }
                uint r = (rgb >> 16) & 0xFFu;
                uint g = (rgb >> 8) & 0xFFu;
                uint b = rgb & 0xFFu;
                var cur = origPref;
                cur.crAccentColor = 0xFF000000u | (b << 16) | (g << 8) | r;
                int hrSet = SetUserColorPreference(ref cur, false);
                if (hrSet != 0)
                {
                    ok = false;
                    err = $"SetUserColorPreference failed at i={i}: 0x{hrSet:X8}";
                    break;
                }
                int regRc = 0;
                uint cb = 0;
                bool forcedCommit = false;
                bool paletteUpdated = false;
                for (int attempt = 0; attempt < 240; attempt++)
                {
                    cb = (uint)palBuf.Length;
                    regRc = RegGetValueW(
                        HKEY_CURRENT_USER,
                        "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                        "AccentPalette",
                        RRF_RT_REG_BINARY,
                        out _,
                        palBuf,
                        ref cb);
                    if (regRc != 0 || cb < 28)
                    {
                        break;
                    }
                    if (!hasPrev || rgb == prevRgb || !palBuf.AsSpan(0, 28).SequenceEqual(prevPalBuf.AsSpan(0, 28)))
                    {
                        paletteUpdated = true;
                        break;
                    }
                    if (!forcedCommit && attempt == 40)
                    {
                        forcedCommit = true;
                        hrSet = SetUserColorPreference(ref cur, true);
                        if (hrSet != 0)
                        {
                            ok = false;
                            err = $"SetUserColorPreference(force) failed at i={i}: 0x{hrSet:X8}";
                            break;
                        }
                    }
                    System.Threading.Thread.Sleep(5);
                }
                if (!ok)
                {
                    break;
                }
                if (regRc != 0 || cb < 28)
                {
                    ok = false;
                    err = $"AccentPalette read failed at i={i}: rc={regRc} cb={cb}";
                    break;
                }
                if (!paletteUpdated)
                {
                    ok = false;
                    err = $"AccentPalette remained stale after 240 polls at i={i}: rgb=#{rgb:X6}";
                    break;
                }
                Buffer.BlockCopy(palBuf, 0, prevPalBuf, 0, 28);
                hasPrev = true;
                prevRgb = rgb;
                uint l3 = ((uint)palBuf[0] << 16) | ((uint)palBuf[1] << 8) | palBuf[2];
                uint l2 = ((uint)palBuf[4] << 16) | ((uint)palBuf[5] << 8) | palBuf[6];
                uint l1 = ((uint)palBuf[8] << 16) | ((uint)palBuf[9] << 8) | palBuf[10];
                uint bs = ((uint)palBuf[12] << 16) | ((uint)palBuf[13] << 8) | palBuf[14];
                uint d1 = ((uint)palBuf[16] << 16) | ((uint)palBuf[17] << 8) | palBuf[18];
                uint d2 = ((uint)palBuf[20] << 16) | ((uint)palBuf[21] << 8) | palBuf[22];
                uint d3 = ((uint)palBuf[24] << 16) | ((uint)palBuf[25] << 8) | palBuf[26];
                lines.Add($"{rgb:X6} {bs:X6} {l1:X6} {l2:X6} {l3:X6} {d1:X6} {d2:X6} {d3:X6}");
            }
        }
        finally
        {
            int hrRestore = SetUserColorPreference(ref origPref, true);
            int hrAfter = GetUserColorPreference(out IMMERSIVE_COLOR_PREFERENCE afterPref, true);
            restored = (hrRestore == 0) && (hrAfter == 0) &&
                       (afterPref.crAccentColor == origPref.crAccentColor) &&
                       (afterPref.crStartColor == origPref.crStartColor);
        }

        string corpusFile = $"{caseId}-corpus.txt";
        File.WriteAllLines(Path.Combine(folder, corpusFile), lines);
        return new Dictionary<string, object?>
        {
            ["ok"] = ok,
            ["restored"] = restored,
            ["count"] = lines.Count,
            ["file"] = corpusFile,
            ["error"] = err,
        };
    }

    private static string HexToUtf8(string hex)
    {
        byte[] b = new byte[hex.Length / 2];
        for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(hex.Substring(i * 2, 2), 16);
        return System.Text.Encoding.UTF8.GetString(b);
    }

    private static int Utf8ByteToUtf16(string s, int targetByte)
    {
        int bytes = 0, u16 = 0;
        while (u16 < s.Length && bytes < targetByte)
        {
            int step = (char.IsHighSurrogate(s[u16]) && u16 + 1 < s.Length && char.IsLowSurrogate(s[u16 + 1])) ? 2 : 1;
            bytes += System.Text.Encoding.UTF8.GetByteCount(s, u16, step);
            u16 += step;
        }
        return u16;
    }

    private static async Task<Dictionary<string, object?>> ProbeTextBreaksBatchAsync(Window window, Grid innerFrame, CaseSpec spec)
    {
        var navResults = new List<List<int>>();
        var paraResults = new List<List<string>>();

        string? navPath = spec.NavFile;
        string? paraPath = spec.ParaFile;

        if (!string.IsNullOrEmpty(navPath) && File.Exists(navPath))
        {
            IntPtr hwnd = WinRT.Interop.WindowNative.GetWindowHandle(window);
            var tbx = new TextBox { Width = 320, Height = 80, AcceptsReturn = true };
            innerFrame.Children.Clear();
            innerFrame.Children.Add(tbx);
            tbx.UpdateLayout();
            if (!tbx.Focus(FocusState.Programmatic))
            {
                throw new InvalidOperationException("ProbeTextBreaksBatchAsync: initial TextBox.Focus failed");
            }
            await Task.Delay(50);
            int scriptIdx = 0;
            foreach (var raw in File.ReadAllLines(navPath))
            {
                if (string.IsNullOrWhiteSpace(raw)) continue;
                var sp = raw.Split(' ');
                string text = HexToUtf8(sp[0]);
                int startByte = int.Parse(sp[1]);
                var keys = sp[2].Split(',');
                tbx.Text = text;
                int startU16 = Utf8ByteToUtf16(text, startByte);
                tbx.SelectionStart = startU16;
                tbx.SelectionLength = 0;
                if (!tbx.Focus(FocusState.Programmatic) || tbx.FocusState == FocusState.Unfocused)
                {
                    throw new InvalidOperationException($"ProbeTextBreaksBatchAsync: TextBox.Focus failed on script {scriptIdx}");
                }
                await Task.Delay(5);
                var steps = new List<int>();
                int keyIdx = 0;
                foreach (var k in keys)
                {
                    if (tbx.FocusState == FocusState.Unfocused)
                    {
                        throw new InvalidOperationException($"ProbeTextBreaksBatchAsync: TextBox lost focus before script {scriptIdx} key {keyIdx} ({k})");
                    }
                    ushort vk = (k == "R" || k == "CR") ? (ushort)0x27 : (ushort)0x25;
                    bool ctrl = (k == "CR" || k == "CL");
                    Script.SendKeyChord(hwnd, vk, ctrl, $"text_breaks[{scriptIdx}][{keyIdx}]:{k}");
                    await Task.Delay(8);
                    if (tbx.FocusState == FocusState.Unfocused)
                    {
                        throw new InvalidOperationException($"ProbeTextBreaksBatchAsync: TextBox lost focus after script {scriptIdx} key {keyIdx} ({k})");
                    }
                    int p = Math.Max(0, Math.Min(tbx.SelectionStart, text.Length));
                    steps.Add(System.Text.Encoding.UTF8.GetByteCount(text, 0, p));
                    keyIdx++;
                }
                navResults.Add(steps);
                scriptIdx++;
            }
        }

        if (!string.IsNullOrEmpty(paraPath) && File.Exists(paraPath))
        {
            var tb = new TextBlock
            {
                FontFamily = new FontFamily("Segoe UI"),
                HorizontalAlignment = HorizontalAlignment.Left,
                VerticalAlignment = VerticalAlignment.Top,
            };
            innerFrame.Children.Clear();
            innerFrame.Children.Add(tb);
            await Task.Delay(30);
            foreach (var raw in File.ReadAllLines(paraPath))
            {
                if (string.IsNullOrWhiteSpace(raw)) continue;
                var sp = raw.Split(' ');
                int wm = int.Parse(sp[0]);
                double w = double.Parse(sp[1]);
                double sz = double.Parse(sp[2]);
                string text = sp.Length > 3 ? HexToUtf8(sp[3]) : "";
                tb.TextWrapping = wm == 0 ? TextWrapping.NoWrap : (wm == 2 ? TextWrapping.WrapWholeWords : TextWrapping.Wrap);
                tb.Width = wm == 0 ? double.NaN : w;
                tb.FontSize = sz;
                tb.Text = text;
                tb.Measure(new Windows.Foundation.Size(wm == 0 ? double.PositiveInfinity : w, double.PositiveInfinity));
                tb.Arrange(new Windows.Foundation.Rect(0, 0, wm == 0 ? tb.DesiredSize.Width : w, tb.DesiredSize.Height));
                tb.UpdateLayout();
                var lines = Dump.ExtractTextLines(tb, 1.0);
                var ranges = new List<string>();
                foreach (var l in lines) ranges.Add($"{l.Utf8Start}:{l.Utf8End}");
                paraResults.Add(ranges);
            }
        }

        return new Dictionary<string, object?>
        {
            ["nav_count"] = navResults.Count,
            ["nav"] = navResults,
            ["para_count"] = paraResults.Count,
            ["paras"] = paraResults,
        };
    }

    private static async Task<Dictionary<string, object?>> ProbeParagraphBatchAsync(Window window, Grid innerFrame, CaseSpec spec)
    {
        var mixed = new List<Dictionary<string, object?>>();
        var align = new List<Dictionary<string, object?>>();
        var trim = new List<Dictionary<string, object?>>();
        var bidi = new List<Dictionary<string, object?>>();
        var bidiSel = new List<Dictionary<string, object?>>();
        var bidiCaret = new List<Dictionary<string, object?>>();
        var bidiCaretKeyLines = new List<(int idx, string[] sp)>();
        static int ParaUtf16ToUtf8(string s, int u16)
        {
            if (u16 <= 0) return 0;
            if (u16 >= s.Length) return System.Text.Encoding.UTF8.GetByteCount(s);
            return System.Text.Encoding.UTF8.GetByteCount(s.AsSpan(0, u16));
        }
        string? paraPath = spec.ParaFile;
        if (!string.IsNullOrEmpty(paraPath) && File.Exists(paraPath))
        {
            foreach (var raw in File.ReadAllLines(paraPath))
            {
                if (string.IsNullOrWhiteSpace(raw)) continue;
                var sp = raw.Split(' ');
                string kind = sp[0];
                var tb = new TextBlock
                {
                    FontFamily = new FontFamily("Segoe UI"),
                    HorizontalAlignment = HorizontalAlignment.Left,
                    VerticalAlignment = VerticalAlignment.Top,
                };
                innerFrame.Children.Clear();
                innerFrame.Children.Add(tb);

                if (kind == "MIXED")
                {
                    double w = double.Parse(sp[1]);
                    string f1 = sp[2] == "1" ? "Consolas" : "Segoe UI";
                    double sz1 = double.Parse(sp[3]);
                    string t1 = HexToUtf8(sp[4]);
                    string f2 = sp[5] == "1" ? "Consolas" : "Segoe UI";
                    double sz2 = double.Parse(sp[6]);
                    string t2 = HexToUtf8(sp[7]);
                    tb.Width = w > 0 ? w : double.NaN;
                    tb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                    var r1 = new Microsoft.UI.Xaml.Documents.Run { Text = t1, FontSize = sz1, FontFamily = new FontFamily(f1) };
                    var r2 = new Microsoft.UI.Xaml.Documents.Run { Text = t2, FontSize = sz2, FontFamily = new FontFamily(f2) };
                    tb.Inlines.Add(r1);
                    tb.Inlines.Add(r2);
                    tb.Measure(new Windows.Foundation.Size(w > 0 ? w : double.PositiveInfinity, double.PositiveInfinity));
                    tb.Arrange(new Windows.Foundation.Rect(0, 0, w > 0 ? w : tb.DesiredSize.Width, tb.DesiredSize.Height));
                    tb.UpdateLayout();
                    var lines = Dump.ExtractTextLines(tb, 1.0);
                    Windows.Foundation.Rect rect1 = r1.ContentStart.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                    Windows.Foundation.Rect rect2 = r2.ContentStart.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                    mixed.Add(new Dictionary<string, object?>
                    {
                        ["line_count"] = lines.Count,
                        ["height"] = lines.Count > 0 ? lines[0].Height : 0.0,
                        ["width"] = lines.Count > 0 ? lines[0].Width : 0.0,
                        ["baseline_offset"] = tb.BaselineOffset,
                        ["r1_top"] = Math.Round(rect1.Top, 3),
                        ["r2_top"] = Math.Round(rect2.Top, 3),
                        ["r1_bot"] = Math.Round(rect1.Top + rect1.Height, 3),
                        ["r2_bot"] = Math.Round(rect2.Top + rect2.Height, 3),
                    });
                }
                else if (kind == "ALIGN")
                {
                    int al = int.Parse(sp[1]);
                    double w = double.Parse(sp[2]);
                    double sz = double.Parse(sp[3]);
                    string text = HexToUtf8(sp[4]);
                    tb.FontFamily = new FontFamily("Consolas");
                    tb.TextAlignment = al == 1 ? TextAlignment.Center : (al == 2 ? TextAlignment.Right : (al == 3 ? TextAlignment.Justify : TextAlignment.Left));
                    tb.TextWrapping = TextWrapping.Wrap;
                    tb.Width = w;
                    tb.FontSize = sz;
                    tb.Text = text;
                    tb.Measure(new Windows.Foundation.Size(w, double.PositiveInfinity));
                    tb.Arrange(new Windows.Foundation.Rect(0, 0, w, tb.DesiredSize.Height));
                    tb.UpdateLayout();
                    var lines = Dump.ExtractTextLines(tb, 1.0);
                    var charXs = new List<double>();
                    double? rawX0 = null;
                    double? rawW0 = null;
                    if (lines.Count > 0 && tb.Inlines.Count == 1 && tb.Inlines[0] is Microsoft.UI.Xaml.Documents.Run arun)
                    {
                        int end0 = lines[0].Utf16End;
                        for (int ci = lines[0].Utf16Start; ci < end0; ci++)
                        {
                            var cp = arun.ContentStart.GetPositionAtOffset(ci, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                            if (cp != null) charXs.Add(cp.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward).Left);
                        }
                        if (charXs.Count > 0)
                        {
                            rawX0 = charXs[0];
                            int visEnd = end0;
                            while (visEnd > lines[0].Utf16Start && text[visEnd - 1] == ' ') visEnd--;
                            var cpEnd = arun.ContentStart.GetPositionAtOffset(visEnd, Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                            if (cpEnd != null)
                            {
                                double rightEdge = cpEnd.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward).Left;
                                if (rightEdge >= rawX0.Value) rawW0 = rightEdge - rawX0.Value;
                            }
                        }
                    }
                    var lineBoxes = new List<Dictionary<string, object?>>();
                    var runForLines = (tb.Inlines.Count == 1 && tb.Inlines[0] is Microsoft.UI.Xaml.Documents.Run rLines) ? rLines : null;
                    foreach (var l in lines)
                    {
                        var lCharXs = new List<double>();
                        if (runForLines != null)
                        {
                            for (int ci = l.Utf16Start; ci < l.Utf16End; ci++)
                            {
                                var cp = runForLines.ContentStart.GetPositionAtOffset(ci, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                                if (cp != null) lCharXs.Add(cp.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward).Left);
                            }
                        }
                        lineBoxes.Add(new Dictionary<string, object?>
                        {
                            ["x"] = l.X,
                            ["y"] = l.Y,
                            ["w"] = l.Width,
                            ["h"] = l.Height,
                            ["char_xs"] = lCharXs,
                        });
                    }
                    align.Add(new Dictionary<string, object?>
                    {
                        ["line_count"] = lines.Count,
                        ["x0"] = rawX0,
                        ["w0"] = rawW0,
                        ["baseline_offset"] = tb.BaselineOffset,
                        ["char_xs"] = charXs,
                        ["lines"] = lineBoxes,
                    });
                }
                else if (kind == "TRIM")
                {
                    int tr = int.Parse(sp[1]);
                    int ml = int.Parse(sp[2]);
                    double w = double.Parse(sp[3]);
                    double sz = double.Parse(sp[4]);
                    string text = HexToUtf8(sp[5]);
                    tb.FontFamily = new FontFamily("Consolas");
                    tb.TextTrimming = tr == 2 ? TextTrimming.WordEllipsis : TextTrimming.CharacterEllipsis;
                    tb.MaxLines = ml;
                    tb.TextWrapping = ml == 1 ? TextWrapping.NoWrap : TextWrapping.Wrap;
                    tb.Width = w;
                    tb.FontSize = sz;
                    tb.Text = text;
                    tb.Measure(new Windows.Foundation.Size(w, double.PositiveInfinity));
                    tb.Arrange(new Windows.Foundation.Rect(0, 0, w, tb.DesiredSize.Height));
                    tb.UpdateLayout();
                    var lines = Dump.ExtractTextLines(tb, 1.0);
                    int visChars = 0;
                    if (lines.Count > 0 && tb.Inlines.Count == 1 && tb.Inlines[0] is Microsoft.UI.Xaml.Documents.Run trun)
                    {
                        var lastL = lines[lines.Count - 1];
                        if (!tb.IsTextTrimmed)
                        {
                            visChars = lastL.Utf16End - lastL.Utf16Start;
                        }
                        else if (lastL.Utf16End > lastL.Utf16Start)
                        {
                            // In WinUI 3 TextBlock, every trimmed character collapses onto the ellipsis's Left coordinate.
                            var cpLast = trun.ContentStart.GetPositionAtOffset(lastL.Utf16End - 1, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                            double ellLeft = cpLast != null ? cpLast.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward).Left : -1.0;
                            for (int ci = lastL.Utf16Start; ci < lastL.Utf16End - 1; ci++)
                            {
                                var cpStart = trun.ContentStart.GetPositionAtOffset(ci, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                                if (cpStart == null) break;
                                double left = cpStart.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward).Left;
                                if (ellLeft >= 0.0 && Math.Abs(left - ellLeft) <= 0.1) break;
                                if (left <= w + 0.5) visChars++;
                            }
                        }
                    }
                    int totalVisChars = visChars;
                    for (int li = 0; li + 1 < lines.Count; li++)
                    {
                        totalVisChars += lines[li].Utf16End - lines[li].Utf16Start;
                    }
                    trim.Add(new Dictionary<string, object?>
                    {
                        ["trimmed"] = tb.IsTextTrimmed,
                        ["line_count"] = lines.Count,
                        ["vis_chars"] = visChars,
                        ["total_vis_chars"] = totalVisChars,
                    });
                }
                else if (kind == "BIDI")
                {
                    int flow = int.Parse(sp[1]);
                    double w = double.Parse(sp[2]);
                    double sz = double.Parse(sp[3]);
                    string text = HexToUtf8(sp[4]);
                    tb.FlowDirection = flow == 1 ? FlowDirection.RightToLeft : FlowDirection.LeftToRight;
                    tb.TextReadingOrder = TextReadingOrder.UseFlowDirection;
                    tb.FontFamily = new FontFamily("Segoe UI");
                    tb.FontSize = sz;
                    tb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                    tb.Width = w > 0 ? w : double.NaN;
                    tb.Text = text;
                    double mw = w > 0 ? w : double.PositiveInfinity;
                    tb.Measure(new Windows.Foundation.Size(mw, double.PositiveInfinity));
                    double arrangeW = w > 0 ? w : Math.Max(tb.DesiredSize.Width, 1.0);
                    tb.Arrange(new Windows.Foundation.Rect(0, 0, arrangeW, Math.Max(tb.DesiredSize.Height, 1.0)));
                    tb.UpdateLayout();
                    var lines = Dump.ExtractTextLines(tb, 1.0);
                    var lineData = new List<Dictionary<string, object?>>();
                    if (tb.Inlines.Count == 1 && tb.Inlines[0] is Microsoft.UI.Xaml.Documents.Run brun)
                    {
                        foreach (var ln in lines)
                        {
                            var chars = new List<Dictionary<string, object?>>();
                            for (int ci = ln.Utf16Start; ci < ln.Utf16End; ci++)
                            {
                                if (char.IsLowSurrogate(text[ci])) continue;
                                int step = (char.IsHighSurrogate(text[ci]) && ci + 1 < ln.Utf16End && char.IsLowSurrogate(text[ci + 1])) ? 2 : 1;
                                var cpStart = brun.ContentStart.GetPositionAtOffset(ci, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                                var cpEnd = brun.ContentStart.GetPositionAtOffset(ci + step, Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                                if (cpStart == null || cpEnd == null) continue;
                                var rStart = cpStart.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                                var rEnd = cpEnd.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                                if (Math.Abs(rEnd.Top - rStart.Top) > 1.0) continue;
                                double localLeft = Math.Min(rStart.Left, rEnd.Left);
                                double localRight = Math.Max(rStart.Left, rEnd.Left);
                                double left = flow == 1 ? (arrangeW - localRight) : localLeft;
                                double width = localRight - localLeft;
                                int u8 = System.Text.Encoding.UTF8.GetByteCount(text.AsSpan(0, ci));
                                chars.Add(new Dictionary<string, object?>
                                {
                                    ["u8"] = u8,
                                    ["x"] = Math.Round(left, 3),
                                    ["w"] = Math.Round(width, 3),
                                });
                            }
                            lineData.Add(new Dictionary<string, object?> { ["chars"] = chars });
                        }
                    }
                    bidi.Add(new Dictionary<string, object?>
                    {
                        ["line_count"] = lines.Count,
                        ["lines"] = lineData,
                    });
                }
                else if (kind == "BIDI_SEL")
                {
                    int flow = int.Parse(sp[1]);
                    double w = double.Parse(sp[2]);
                    double sz = double.Parse(sp[3]);
                    int aByte = int.Parse(sp[4]);
                    int bByte = int.Parse(sp[5]);
                    string text = HexToUtf8(sp[6]);
                    tb.FlowDirection = flow == 1 ? FlowDirection.RightToLeft : FlowDirection.LeftToRight;
                    tb.TextReadingOrder = TextReadingOrder.UseFlowDirection;
                    tb.FontFamily = new FontFamily("Segoe UI");
                    tb.FontSize = sz;
                    tb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                    tb.Width = w > 0 ? w : double.NaN;
                    tb.Text = text;
                    double mw = w > 0 ? w : double.PositiveInfinity;
                    tb.Measure(new Windows.Foundation.Size(mw, double.PositiveInfinity));
                    double arrangeW = w > 0 ? w : Math.Max(tb.DesiredSize.Width, 1.0);
                    tb.Arrange(new Windows.Foundation.Rect(0, 0, arrangeW, Math.Max(tb.DesiredSize.Height, 1.0)));
                    tb.UpdateLayout();
                    var lines = Dump.ExtractTextLines(tb, 1.0);
                    var rects = new List<Dictionary<string, object?>>();
                    if (tb.Inlines.Count == 1 && tb.Inlines[0] is Microsoft.UI.Xaml.Documents.Run srun)
                    {
                        int loB = Math.Min(aByte, bByte);
                        int hiB = Math.Max(aByte, bByte);
                        for (int li = 0; li < lines.Count; li++)
                        {
                            var ln = lines[li];
                            var spans = new List<(double x0, double x1)>();
                            for (int ci = ln.Utf16Start; ci < ln.Utf16End; ci++)
                            {
                                if (char.IsLowSurrogate(text[ci])) continue;
                                int u8 = System.Text.Encoding.UTF8.GetByteCount(text.AsSpan(0, ci));
                                int u8Next = System.Text.Encoding.UTF8.GetByteCount(text.AsSpan(0, ci + (char.IsHighSurrogate(text[ci]) ? 2 : 1)));
                                if (u8 < hiB && u8Next > loB)
                                {
                                    int step = (char.IsHighSurrogate(text[ci]) && ci + 1 < ln.Utf16End && char.IsLowSurrogate(text[ci + 1])) ? 2 : 1;
                                    var cpStart = srun.ContentStart.GetPositionAtOffset(ci, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                                    var cpEnd = srun.ContentStart.GetPositionAtOffset(ci + step, Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                                    if (cpStart == null || cpEnd == null) continue;
                                    var rStart = cpStart.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                                    var rEnd = cpEnd.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                                    if (Math.Abs(rEnd.Top - rStart.Top) > 1.0) continue;
                                    double localLeft = Math.Min(rStart.Left, rEnd.Left);
                                    double localRight = Math.Max(rStart.Left, rEnd.Left);
                                    double x0 = flow == 1 ? (arrangeW - localRight) : localLeft;
                                    double x1 = flow == 1 ? (arrangeW - localLeft) : localRight;
                                    if (x1 > x0) spans.Add((x0, x1));
                                }
                            }
                            spans.Sort((p, q) => p.x0.CompareTo(q.x0));
                            foreach (var spn in spans)
                            {
                                if (rects.Count > 0 && (int)rects[^1]["line"]! == li &&
                                    spn.x0 <= (double)rects[^1]["x"]! + (double)rects[^1]["w"]! + 1.0)
                                {
                                    double prevX = (double)rects[^1]["x"]!;
                                    double prevX1 = prevX + (double)rects[^1]["w"]!;
                                    double newX1 = Math.Max(prevX1, spn.x1);
                                    rects[^1]["w"] = Math.Round(newX1 - prevX, 3);
                                }
                                else
                                {
                                    rects.Add(new Dictionary<string, object?>
                                    {
                                        ["line"] = li,
                                        ["x"] = Math.Round(spn.x0, 3),
                                        ["w"] = Math.Round(spn.x1 - spn.x0, 3),
                                    });
                                }
                            }
                        }
                    }
                    bidiSel.Add(new Dictionary<string, object?>
                    {
                        ["rect_count"] = rects.Count,
                        ["rects"] = rects,
                    });
                }
                else if (kind == "BIDI_CARET")
                {
                    int flow = int.Parse(sp[1]);
                    double w = double.Parse(sp[2]);
                    double sz = double.Parse(sp[3]);
                    string text = HexToUtf8(sp[4]);
                    tb.FlowDirection = flow == 1 ? FlowDirection.RightToLeft : FlowDirection.LeftToRight;
                    tb.TextReadingOrder = TextReadingOrder.UseFlowDirection;
                    tb.FontFamily = new FontFamily("Segoe UI");
                    tb.FontSize = sz;
                    tb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                    tb.Width = w > 0 ? w : double.NaN;
                    tb.Text = text;
                    double mw = w > 0 ? w : double.PositiveInfinity;
                    tb.Measure(new Windows.Foundation.Size(mw, double.PositiveInfinity));
                    double arrangeW = w > 0 ? w : Math.Max(tb.DesiredSize.Width, 1.0);
                    tb.Arrange(new Windows.Foundation.Rect(0, 0, arrangeW, Math.Max(tb.DesiredSize.Height, 1.0)));
                    tb.UpdateLayout();
                    double homeX = 0.0, endX = 0.0;
                    if (tb.Inlines.Count == 1 && tb.Inlines[0] is Microsoft.UI.Xaml.Documents.Run crun && text.Length > 0)
                    {
                        var p0 = crun.ContentStart.GetPositionAtOffset(0, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                        var pe = crun.ContentEnd.GetPositionAtOffset(0, Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                        if (p0 != null)
                        {
                            var r0 = p0.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                            homeX = flow == 1 ? (arrangeW - r0.Left) : r0.Left;
                        }
                        if (pe != null)
                        {
                            var re = pe.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                            endX = flow == 1 ? (arrangeW - re.Left) : re.Left;
                        }
                    }
                    int bcIdx = bidiCaret.Count;
                    bidiCaret.Add(new Dictionary<string, object?>
                    {
                        ["home_x"] = Math.Round(homeX, 3),
                        ["end_x"] = Math.Round(endX, 3),
                    });
                    if (sp.Length >= 6 && !string.IsNullOrWhiteSpace(sp[5]))
                    {
                        bidiCaretKeyLines.Add((bcIdx, sp));
                    }
                }
            }
            await Task.Yield();
        }
        if (bidiCaretKeyLines.Count > 0)
        {
            var reb = new RichEditBox
            {
                FontFamily = new FontFamily("Segoe UI"),
                AcceptsReturn = true,
                HorizontalAlignment = HorizontalAlignment.Left,
                VerticalAlignment = VerticalAlignment.Top,
            };
            innerFrame.Children.Clear();
            innerFrame.Children.Add(reb);
            await Task.Delay(25);
            IntPtr hwnd = WinRT.Interop.WindowNative.GetWindowHandle(window);
            foreach (var (bcIdx, sp) in bidiCaretKeyLines)
            {
                int flow = int.Parse(sp[1]);
                double w = double.Parse(sp[2]);
                double sz = double.Parse(sp[3]);
                string text = HexToUtf8(sp[4]);
                string[] acts = sp[5].Split(',');
                reb.FlowDirection = flow == 1 ? FlowDirection.RightToLeft : FlowDirection.LeftToRight;
                reb.TextReadingOrder = TextReadingOrder.UseFlowDirection;
                reb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                reb.Width = w > 0 ? w : 420;
                reb.Height = 160;
                reb.FontSize = sz;
                reb.Document.SetText(Microsoft.UI.Text.TextSetOptions.None, text);
                reb.Document.Selection.SetRange(0, 0);
                bool focused = reb.Focus(FocusState.Programmatic);
                await Task.Delay(25);
                if (!focused || reb.FocusState == FocusState.Unfocused)
                {
                    throw new InvalidOperationException("RichEditBox failed to acquire focus for BIDI_CARET key probe");
                }
                reb.Document.Selection.GetRect(Microsoft.UI.Text.PointOptions.ClientCoordinates, out var initRect, out _);
                var steps = new List<Dictionary<string, object?>>();
                foreach (string rawAct in acts)
                {
                    bool shift = rawAct.StartsWith("S+", StringComparison.Ordinal);
                    string mv = shift ? rawAct.Substring(2) : rawAct;
                    bool ctrl = false;
                    ushort vk = 0;
                    if (mv == "L") vk = 0x25;
                    else if (mv == "R") vk = 0x27;
                    else if (mv == "WL") { vk = 0x25; ctrl = true; }
                    else if (mv == "WR") { vk = 0x27; ctrl = true; }
                    else if (mv == "U") vk = 0x26;
                    else if (mv == "D") vk = 0x28;
                    else if (mv == "H") vk = 0x24;
                    else if (mv == "E") vk = 0x23;
                    if (vk != 0)
                    {
                        Script.SendKeyChord(hwnd, vk, ctrl, $"bidi-{rawAct}", shift);
                        await Task.Delay(35);
                    }
                    int stPos = reb.Document.Selection.StartPosition;
                    int enPos = reb.Document.Selection.EndPosition;
                    bool startActive = (reb.Document.Selection.Options & Microsoft.UI.Text.SelectionOptions.StartActive) != 0;
                    int activePos = startActive ? stPos : enPos;
                    int maxLen = text.Length;
                    reb.Document.Selection.GetRect(Microsoft.UI.Text.PointOptions.ClientCoordinates, out var srect, out _);
                    steps.Add(new Dictionary<string, object?>
                    {
                        ["active"] = ParaUtf16ToUtf8(text, Math.Min(activePos, maxLen)),
                        ["x"] = Math.Round(srect.X, 1),
                        ["y"] = (int)Math.Round(srect.Y),
                    });
                }
                bidiCaret[bcIdx]["start_x"] = Math.Round(initRect.X, 1);
                bidiCaret[bcIdx]["start_y"] = (int)Math.Round(initRect.Y);
                bidiCaret[bcIdx]["steps"] = steps;
            }
        }
        return new Dictionary<string, object?>
        {
            ["mixed"] = mixed,
            ["align"] = align,
            ["trim"] = trim,
            ["bidi"] = bidi,
            ["bidi_sel"] = bidiSel,
            ["bidi_caret"] = bidiCaret,
        };
    }

    private static async Task<Dictionary<string, object?>> ProbeCaretBatchAsync(Window window, Grid innerFrame, CaseSpec spec)
    {
        var caretOut = new List<Dictionary<string, object?>>();
        var hitOut = new List<Dictionary<string, object?>>();
        var selOut = new List<Dictionary<string, object?>>();
        var keyOut = new List<Dictionary<string, object?>>();
        string? paraPath = spec.ParaFile;
        if (string.IsNullOrWhiteSpace(paraPath) || !File.Exists(paraPath))
        {
            return new Dictionary<string, object?>
            {
                ["caret"] = caretOut,
                ["hit"] = hitOut,
                ["sel"] = selOut,
                ["key"] = keyOut,
            };
        }

        var rtb = new RichTextBlock
        {
            FontFamily = new FontFamily(string.IsNullOrWhiteSpace(spec.FontFamily) ? "Consolas" : spec.FontFamily),
            IsTextSelectionEnabled = true,
            HorizontalAlignment = HorizontalAlignment.Left,
            VerticalAlignment = VerticalAlignment.Top,
            Padding = new Thickness(0),
            Margin = new Thickness(0),
        };
        innerFrame.Children.Clear();
        innerFrame.Children.Add(rtb);
        await Task.Delay(25);

        static int Utf16ToUtf8(string s, int u16)
        {
            if (u16 <= 0) return 0;
            if (u16 >= s.Length) return System.Text.Encoding.UTF8.GetByteCount(s);
            return System.Text.Encoding.UTF8.GetByteCount(s.AsSpan(0, u16));
        }

        string[] rawLines = File.ReadAllLines(paraPath);
        var keyLines = new List<string[]>();
        var wrapOut = new List<Dictionary<string, object?>>();
        foreach (string raw in rawLines)
        {
            if (string.IsNullOrWhiteSpace(raw)) continue;
            string[] sp = raw.Split(' ');
            string kind = sp[0];
            if (kind == "CARET")
            {
                double w = double.Parse(sp[1]);
                double sz = double.Parse(sp[2]);
                string text = HexToUtf8(sp[3]);
                rtb.Blocks.Clear();
                rtb.FontSize = sz;
                rtb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                rtb.Width = w > 0 ? w : double.NaN;
                var para = new Microsoft.UI.Xaml.Documents.Paragraph();
                var run = new Microsoft.UI.Xaml.Documents.Run { Text = text };
                para.Inlines.Add(run);
                rtb.Blocks.Add(para);
                double mw = w > 0 ? w : double.PositiveInfinity;
                rtb.Measure(new Windows.Foundation.Size(mw, double.PositiveInfinity));
                double arrangeW = w > 0 ? w : Math.Max(rtb.DesiredSize.Width + 64.0, 200.0);
                rtb.Arrange(new Windows.Foundation.Rect(0, 0, arrangeW, rtb.DesiredSize.Height));
                rtb.UpdateLayout();

                var xs = new List<double>();
                var ys = new List<double>();
                var hs = new List<double>();
                var bs = new List<int>();
                var te = System.Globalization.StringInfo.GetTextElementEnumerator(text);
                var bounds = new List<int>();
                while (te.MoveNext()) bounds.Add(te.ElementIndex);
                bounds.Add(text.Length);
                foreach (int u16 in bounds)
                {
                    var dir = (u16 < text.Length)
                        ? Microsoft.UI.Xaml.Documents.LogicalDirection.Forward
                        : Microsoft.UI.Xaml.Documents.LogicalDirection.Backward;
                    var ptr = run.ContentStart.GetPositionAtOffset(u16, dir);
                    var rc = ptr != null ? ptr.GetCharacterRect(dir) : new Windows.Foundation.Rect(0, 0, 0, 0);
                    double cx = (u16 < text.Length) ? rc.Left : (rc.Left + rc.Width);
                    bs.Add(Utf16ToUtf8(text, u16));
                    xs.Add(Math.Round(cx, 3));
                    ys.Add(Math.Round(rc.Top, 3));
                    hs.Add(Math.Round(rc.Height, 3));
                }
                caretOut.Add(new Dictionary<string, object?>
                {
                    ["bytes"] = bs,
                    ["xs"] = xs,
                    ["ys"] = ys,
                    ["hs"] = hs,
                });
            }
            else if (kind == "HIT")
            {
                double w = double.Parse(sp[1]);
                double sz = double.Parse(sp[2]);
                int step = int.Parse(sp[3]);
                string text = HexToUtf8(sp[4]);
                rtb.Blocks.Clear();
                rtb.FontSize = sz;
                rtb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                rtb.Width = w > 0 ? w : double.NaN;
                var para = new Microsoft.UI.Xaml.Documents.Paragraph();
                var run = new Microsoft.UI.Xaml.Documents.Run { Text = text };
                para.Inlines.Add(run);
                rtb.Blocks.Add(para);
                double mw = w > 0 ? w : double.PositiveInfinity;
                rtb.Measure(new Windows.Foundation.Size(mw, double.PositiveInfinity));
                double arrangeW = w > 0 ? w : Math.Max(rtb.DesiredSize.Width + 64.0, 200.0);
                rtb.Arrange(new Windows.Foundation.Rect(0, 0, arrangeW, rtb.DesiredSize.Height));
                rtb.UpdateLayout();
                await Task.Delay(25);

                var p0 = run.ContentStart.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                var pEnd = run.ContentEnd.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                double midY = p0.Top + p0.Height * 0.5;
                int maxPx = (int)Math.Ceiling(pEnd.Left + pEnd.Width) + 4;
                // Precompute UTF-16 offset -> TextPointer for exact comparison with GetPositionFromPoint.
                var ptrs = new List<Microsoft.UI.Xaml.Documents.TextPointer>(text.Length + 1);
                for (int i = 0; i <= text.Length; i++)
                {
                    ptrs.Add(run.ContentStart.GetPositionAtOffset(i, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward));
                }
                var hits = new List<int>();
                for (int px = 0; px <= maxPx; px += step)
                {
                    var hp = rtb.GetPositionFromPoint(new Windows.Foundation.Point(px, midY));
                    int bestU16 = text.Length;
                    if (hp != null)
                    {
                        for (int i = 0; i < ptrs.Count; i++)
                        {
                            if (ptrs[i] != null && ptrs[i].Offset == hp.Offset)
                            {
                                bestU16 = i;
                                break;
                            }
                        }
                    }
                    hits.Add(Utf16ToUtf8(text, bestU16));
                }
                hitOut.Add(new Dictionary<string, object?>
                {
                    ["max_px"] = maxPx,
                    ["hits"] = hits,
                });
            }
            else if (kind == "WRAP")
            {
                double w = double.Parse(sp[1]);
                double sz = double.Parse(sp[2]);
                int u16 = int.Parse(sp[3]);
                string text = HexToUtf8(sp[4]);
                rtb.Blocks.Clear();
                rtb.FontSize = sz;
                rtb.TextWrapping = TextWrapping.Wrap;
                rtb.Width = w;
                var para = new Microsoft.UI.Xaml.Documents.Paragraph();
                var run = new Microsoft.UI.Xaml.Documents.Run { Text = text };
                para.Inlines.Add(run);
                rtb.Blocks.Add(para);
                rtb.Measure(new Windows.Foundation.Size(w, double.PositiveInfinity));
                rtb.Arrange(new Windows.Foundation.Rect(0, 0, w, rtb.DesiredSize.Height));
                rtb.UpdateLayout();
                var pF = run.ContentStart.GetPositionAtOffset(u16, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                var pB = run.ContentStart.GetPositionAtOffset(u16, Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                var rF = pF != null ? pF.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward) : new Windows.Foundation.Rect();
                var rB = pB != null ? pB.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward) : new Windows.Foundation.Rect();
                wrapOut.Add(new Dictionary<string, object?>
                {
                    ["lx"] = Math.Round(rF.Left, 3),
                    ["ly"] = Math.Round(rF.Top, 3),
                    ["tx"] = Math.Round(rB.Left, 3),
                    ["ty"] = Math.Round(rB.Top, 3),
                });
            }
            else if (kind == "SEL")
            {
                double w = double.Parse(sp[1]);
                double sz = double.Parse(sp[2]);
                int aU16 = int.Parse(sp[3]);
                int bU16 = int.Parse(sp[4]);
                string text = HexToUtf8(sp[5]);
                rtb.Blocks.Clear();
                rtb.FontSize = sz;
                rtb.TextWrapping = w > 0 ? TextWrapping.Wrap : TextWrapping.NoWrap;
                rtb.Width = w > 0 ? w : 320.0;
                var para = new Microsoft.UI.Xaml.Documents.Paragraph();
                var run = new Microsoft.UI.Xaml.Documents.Run { Text = text };
                para.Inlines.Add(run);
                rtb.Blocks.Add(para);
                double mw = w > 0 ? w : double.PositiveInfinity;
                rtb.Measure(new Windows.Foundation.Size(mw, double.PositiveInfinity));
                double arrangeW = w > 0 ? w : 320.0;
                rtb.Arrange(new Windows.Foundation.Rect(0, 0, arrangeW, rtb.DesiredSize.Height));
                rtb.UpdateLayout();
                await Task.Delay(20);

                rtb.UseSystemFocusVisuals = false;
                rtb.SelectionHighlightColor = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0, 255, 0));
                rtb.Foreground = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 255, 0, 0));
                rtb.Focus(FocusState.Programmatic);
                int lo = Math.Min(aU16, bU16), hi = Math.Max(aU16, bU16);
                var pA = run.ContentStart.GetPositionAtOffset(lo, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                var pB = run.ContentStart.GetPositionAtOffset(hi, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                if (pA != null && pB != null) rtb.Select(pA, pB);
                await Task.Delay(30);
                string selText = rtb.SelectedText ?? "";
                int paintedBluePx = 0;
                var rtbBmp = new Microsoft.UI.Xaml.Media.Imaging.RenderTargetBitmap();
                await rtbBmp.RenderAsync(rtb);
                var pixBuf = await rtbBmp.GetPixelsAsync();
                byte[] pixBytes = System.Runtime.InteropServices.WindowsRuntime.WindowsRuntimeBufferExtensions.ToArray(pixBuf);
                for (int pi = 0; pi + 3 < pixBytes.Length; pi += 4)
                {
                    if (pixBytes[pi + 1] > 70 && pixBytes[pi + 1] > pixBytes[pi] + 40) paintedBluePx++;
                }
                var rects = new List<Dictionary<string, double>>();
                double curTop = double.NaN, curLeft = 0, curRight = 0, curHeight = 0;
                double spaceW = 0.0;
                if (text.Length > 0)
                {
                    var sp0 = run.ContentStart.GetPositionAtOffset(0, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                    var sp1 = run.ContentStart.GetPositionAtOffset(1, Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                    if (sp0 != null && sp1 != null)
                    {
                        double d = sp1.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward).Left
                                 - sp0.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward).Left;
                        if (d > 0.0) spaceW = d;
                    }
                }
                for (int i = lo; i < hi; i++)
                {
                    if (text[i] == '\r') continue;
                    if (text[i] == '\n')
                    {
                        if (!double.IsNaN(curTop))
                        {
                            rects.Add(new Dictionary<string, double>
                            {
                                ["x"] = Math.Round(curLeft, 3),
                                ["y"] = Math.Round(curTop, 3),
                                ["w"] = Math.Round(curRight - curLeft, 3),
                                ["h"] = Math.Round(curHeight, 3),
                            });
                            curTop = double.NaN;
                        }
                        else
                        {
                            var cpNl = run.ContentStart.GetPositionAtOffset(i, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                            if (cpNl != null)
                            {
                                var rcNl = cpNl.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                                rects.Add(new Dictionary<string, double>
                                {
                                    ["x"] = Math.Round(rcNl.Left, 3),
                                    ["y"] = Math.Round(rcNl.Top, 3),
                                    ["w"] = 1.0,
                                    ["h"] = Math.Round(rcNl.Height, 3),
                                });
                            }
                        }
                        continue;
                    }
                    var cpL = run.ContentStart.GetPositionAtOffset(i, Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                    var cpR = run.ContentStart.GetPositionAtOffset(i + 1, Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                    if (cpL == null) continue;
                    var rc = cpL.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Forward);
                    double cRight = rc.Left + Math.Max(rc.Width, 0.0);
                    if (cpR != null)
                    {
                        var rcR = cpR.GetCharacterRect(Microsoft.UI.Xaml.Documents.LogicalDirection.Backward);
                        if (Math.Abs(rcR.Top - rc.Top) <= 1.0 && rcR.Left > cRight) cRight = rcR.Left;
                    }
                    if (double.IsNaN(curTop) || Math.Abs(rc.Top - curTop) > 1.0)
                    {
                        if (!double.IsNaN(curTop))
                        {
                            rects.Add(new Dictionary<string, double>
                            {
                                ["x"] = Math.Round(curLeft, 3),
                                ["y"] = Math.Round(curTop, 3),
                                ["w"] = Math.Round(curRight - curLeft, 3),
                                ["h"] = Math.Round(curHeight, 3),
                            });
                        }
                        curTop = rc.Top;
                        curLeft = rc.Left;
                        curRight = cRight;
                        curHeight = rc.Height;
                    }
                    else
                    {
                        curLeft = Math.Min(curLeft, rc.Left);
                        curRight = Math.Max(curRight, cRight);
                        curHeight = Math.Max(curHeight, rc.Height);
                    }
                }
                if (!double.IsNaN(curTop))
                {
                    rects.Add(new Dictionary<string, double>
                    {
                        ["x"] = Math.Round(curLeft, 3),
                        ["y"] = Math.Round(curTop, 3),
                        ["w"] = Math.Round(curRight - curLeft, 3),
                        ["h"] = Math.Round(curHeight, 3),
                    });
                }
                int bmpW = rtbBmp.PixelWidth;
                int bmpH = rtbBmp.PixelHeight;
                var paintedBands = new List<Dictionary<string, int>>();
                foreach (var r in rects)
                {
                    int y0 = Math.Max(0, (int)Math.Ceiling(r["y"]) + 2);
                    int y1 = Math.Min(bmpH, (int)Math.Floor(r["y"] + r["h"]) - 2);
                    if (y1 <= y0) { y0 = Math.Max(0, (int)Math.Round(r["y"] + r["h"] * 0.5)); y1 = Math.Min(bmpH, y0 + 1); }
                    int bPx = 0, bMinX = bmpW, bMaxX = -1;
                    for (int py = y0; py < y1; py++)
                    {
                        for (int px = 0; px < bmpW; px++)
                        {
                            int pi = (py * bmpW + px) * 4;
                            if (pi + 3 < pixBytes.Length && pixBytes[pi + 1] > 70 && pixBytes[pi + 1] > pixBytes[pi] + 40)
                            {
                                bPx++;
                                if (px < bMinX) bMinX = px;
                                if (px > bMaxX) bMaxX = px;
                            }
                        }
                    }
                    paintedBands.Add(new Dictionary<string, int>
                    {
                        ["px"] = bPx,
                        ["min_x"] = bPx > 0 ? bMinX : -1,
                        ["max_x"] = bPx > 0 ? bMaxX : -1,
                    });
                }
                selOut.Add(new Dictionary<string, object?> { ["rects"] = rects, ["selected_text"] = selText, ["painted_blue_px"] = paintedBluePx, ["painted_bands"] = paintedBands });
            }
            else if (kind == "KEY" || kind == "MKEY")
            {
                keyLines.Add(sp);
            }
        }

        if (keyLines.Count > 0)
        {
            var reb = new RichEditBox
            {
                FontFamily = new FontFamily("Consolas"),
                AcceptsReturn = true,
                TextWrapping = TextWrapping.Wrap,
                HorizontalAlignment = HorizontalAlignment.Left,
                VerticalAlignment = VerticalAlignment.Top,
            };
            innerFrame.Children.Clear();
            innerFrame.Children.Add(reb);
            await Task.Delay(25);
            IntPtr hwnd = WinRT.Interop.WindowNative.GetWindowHandle(window);

            foreach (var sp in keyLines)
            {
                double w = double.Parse(sp[1]);
                double sz = double.Parse(sp[2]);
                double vh = double.Parse(sp[3]);
                string text = HexToUtf8(sp[4]);
                string[] acts = sp[5].Split(',');
                reb.Width = w > 0 ? w : 320;
                reb.Height = vh > 0 ? vh : 160;
                reb.FontSize = sz;
                reb.Document.SetText(Microsoft.UI.Text.TextSetOptions.None, text);
                if (sp[0] == "MKEY")
                {
                    int nl1 = text.IndexOf('\n');
                    int nl2 = nl1 >= 0 ? text.IndexOf('\n', nl1 + 1) : -1;
                    if (nl1 >= 0 && nl2 > nl1)
                    {
                        /* ITextCharacterFormat.Size is in points (21 pt = 28 DIP at 96 DPI). */
                        reb.Document.GetRange(nl1 + 1, nl2 + 1).CharacterFormat.Size = 21f;
                    }
                }
                reb.Document.Selection.SetRange(0, 0);
                bool focused = reb.Focus(FocusState.Programmatic);
                await Task.Delay(25);
                if (!focused || reb.FocusState == FocusState.Unfocused)
                {
                    throw new InvalidOperationException("RichEditBox failed to acquire focus for caret KEY probe");
                }
                var steps = new List<Dictionary<string, int>>();
                foreach (string rawAct in acts)
                {
                    bool shift = rawAct.StartsWith("S+", StringComparison.Ordinal);
                    string mv = shift ? rawAct.Substring(2) : rawAct;
                    bool ctrl = false;
                    ushort vk = 0;
                    if (mv == "L") vk = 0x25;
                    else if (mv == "R") vk = 0x27;
                    else if (mv == "WL") { vk = 0x25; ctrl = true; }
                    else if (mv == "WR") { vk = 0x27; ctrl = true; }
                    else if (mv == "U") vk = 0x26;
                    else if (mv == "D") vk = 0x28;
                    else if (mv == "H") vk = 0x24;
                    else if (mv == "E") vk = 0x23;
                    else if (mv == "DH") { vk = 0x24; ctrl = true; }
                    else if (mv == "DE") { vk = 0x23; ctrl = true; }
                    else if (mv == "PU") { vk = 0x26; ctrl = true; }
                    else if (mv == "PD") { vk = 0x28; ctrl = true; }
                    else if (mv == "PGU") vk = 0x21;
                    else if (mv == "PGD") vk = 0x22;
                    if (vk != 0)
                    {
                        Script.SendKeyChord(hwnd, vk, ctrl, $"caret-{rawAct}", shift);
                        await Task.Delay(25);
                        await Task.Delay(25);
                    }
                    int stPos = reb.Document.Selection.StartPosition;
                    int enPos = reb.Document.Selection.EndPosition;
                    bool startActive = (reb.Document.Selection.Options & Microsoft.UI.Text.SelectionOptions.StartActive) != 0;
                    int anchorPos = startActive ? enPos : stPos;
                    int activePos = startActive ? stPos : enPos;
                    int maxLen = text.Length;
                    reb.Document.Selection.GetRect(Microsoft.UI.Text.PointOptions.ClientCoordinates, out var srect, out _);
                    steps.Add(new Dictionary<string, int>
                    {
                        ["anchor"] = Utf16ToUtf8(text, Math.Min(anchorPos, maxLen)),
                        ["active"] = Utf16ToUtf8(text, Math.Min(activePos, maxLen)),
                        ["y"] = (int)Math.Round(srect.Y),
                    });
                }
                keyOut.Add(new Dictionary<string, object?> { ["steps"] = steps });
            }
        }

        return new Dictionary<string, object?>
        {
            ["caret"] = caretOut,
            ["hit"] = hitOut,
            ["wrap"] = wrapOut,
            ["sel"] = selOut,
            ["key"] = keyOut,
        };
    }

    private static POINTER_TOUCH_INFO MakeTouchContact(uint id, int screenX, int screenY, uint flags)
    {
        var pti = new POINTER_TOUCH_INFO();
        pti.pointerInfo.pointerType = 2; // PT_TOUCH
        pti.pointerInfo.pointerId = id;
        pti.pointerInfo.pointerFlags = flags;
        pti.pointerInfo.ptPixelLocation = new WinPoint { X = screenX, Y = screenY };
        pti.touchFlags = 0; // TOUCH_FLAG_NONE
        pti.touchMask = 0x0001 | 0x0002 | 0x0004; // CONTACTAREA | ORIENTATION | PRESSURE
        pti.rcContact = new WIN_RECT { Left = screenX - 2, Top = screenY - 2, Right = screenX + 2, Bottom = screenY + 2 };
        pti.orientation = 90;
        pti.pressure = 512;
        return pti;
    }

    private sealed class BounceTrackerOwner : Microsoft.UI.Composition.Interactions.IInteractionTrackerOwner
    {
        public readonly List<(double t, double y)> Samples = new();
        public System.Diagnostics.Stopwatch? Sw;
        public bool Recording;
        public void CustomAnimationStateEntered(Microsoft.UI.Composition.Interactions.InteractionTracker sender, Microsoft.UI.Composition.Interactions.InteractionTrackerCustomAnimationStateEnteredArgs args) { }
        public void IdleStateEntered(Microsoft.UI.Composition.Interactions.InteractionTracker sender, Microsoft.UI.Composition.Interactions.InteractionTrackerIdleStateEnteredArgs args) { }
        public void InertiaStateEntered(Microsoft.UI.Composition.Interactions.InteractionTracker sender, Microsoft.UI.Composition.Interactions.InteractionTrackerInertiaStateEnteredArgs args)
        {
            if (Recording && Sw != null)
            {
                Sw.Restart();
            }
        }
        public void InteractingStateEntered(Microsoft.UI.Composition.Interactions.InteractionTracker sender, Microsoft.UI.Composition.Interactions.InteractionTrackerInteractingStateEnteredArgs args) { }
        public void RequestIgnored(Microsoft.UI.Composition.Interactions.InteractionTracker sender, Microsoft.UI.Composition.Interactions.InteractionTrackerRequestIgnoredArgs args) { }
        public void ValuesChanged(Microsoft.UI.Composition.Interactions.InteractionTracker sender, Microsoft.UI.Composition.Interactions.InteractionTrackerValuesChangedArgs args)
        {
            if (Recording && Sw != null)
            {
                Samples.Add((Sw.Elapsed.TotalMilliseconds, args.Position.Y));
            }
        }
    }

    private static async Task<Dictionary<string, object?>> ProbeGestureBatchAsync(Window window, Grid innerFrame)
    {
        // Drive REAL live WinUI 3 controls (Border, Popup, InteractionTracker) via Win32 InjectTouchInput and
        // observe real WinUI 3 gesture events (tap, double-tap, hold, drag, two-finger pinch, two-finger
        // cancel, pop-up two-finger delivery, Border ManipulationDelta free inertia, and InteractionTracker bounce).
        const uint PF_DOWN = 0x00010000;
        const uint PF_UPDATE = 0x00020000;
        const uint PF_UP = 0x00040000;
        const uint PF_INRANGE = 0x00000002;
        const uint PF_INCONTACT = 0x00000004;
        const uint PF_CANCELED = 0x00008000;

        if (!InitializeTouchInjection(10, 0x3 /* TOUCH_FEEDBACK_NONE */))
        {
            throw new InvalidOperationException($"InitializeTouchInjection failed: win32={System.Runtime.InteropServices.Marshal.GetLastWin32Error()}");
        }

        IntPtr hwnd = WinRT.Interop.WindowNative.GetWindowHandle(window);
        var host = new Grid { Width = 260, Height = 200, HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Top };
        var pad = new Border
        {
            Width = 260,
            Height = 200,
            Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x30, 0x30, 0x30)),
            ManipulationMode = Microsoft.UI.Xaml.Input.ManipulationModes.TranslateX |
                               Microsoft.UI.Xaml.Input.ManipulationModes.TranslateY |
                               Microsoft.UI.Xaml.Input.ManipulationModes.Scale,
            IsTapEnabled = true,
            IsDoubleTapEnabled = true,
            IsHoldingEnabled = true,
        };
        host.Children.Add(pad);
        var prevChildren = innerFrame.Children.ToList();
        innerFrame.Children.Clear();
        innerFrame.Children.Add(host);
        host.UpdateLayout();
        await Task.Delay(80);

        double rscale = pad.XamlRoot?.RasterizationScale ?? 1.0;
        WinPoint ToScreen(UIElement el, double dipX, double dipY)
        {
            var pt = el.TransformToVisual(null).TransformPoint(new Windows.Foundation.Point(dipX, dipY));
            var wp = new WinPoint { X = (int)Math.Round(pt.X * rscale), Y = (int)Math.Round(pt.Y * rscale) };
            ClientToScreen(hwnd, ref wp);
            return wp;
        }

        var winSeq = new List<string>();
        var cancelSeq = new List<string>();
        var idMap = new Dictionary<uint, int>();
        bool recordWinSeq = false, recordCancelSeq = false;
        int winMouseEvents = 0;

        string NormId(uint rawId)
        {
            if (!idMap.TryGetValue(rawId, out int idx)) { idx = idMap.Count; idMap[rawId] = idx; }
            return idx.ToString();
        }

        var gestSeq = new List<string>();
        var gestTimes = new List<int>();
        int tapCount = 0, doubleTapCount = 0, holdStartCount = 0, holdEndCount = 0;
        int manipStartCount = 0, manipEndCount = 0;
        double maxDragX = 0.0, maxPinchScale = 1.0;
        long pressTick = 0, gestBaseTick = 0, holdStartMs = -1;
        int manipStartIdx = -1;
        var sw = System.Diagnostics.Stopwatch.StartNew();
        var pressedIds = new HashSet<uint>();
        var canceledIds = new HashSet<uint>();
        var releasedIds = new HashSet<uint>();

        pad.PointerPressed += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) winMouseEvents++;
            pressedIds.Add(e.Pointer.PointerId);
            pressTick = sw.ElapsedMilliseconds;
            string tok = "DOWN:" + NormId(e.Pointer.PointerId);
            if (recordWinSeq) winSeq.Add(tok);
            if (recordCancelSeq) cancelSeq.Add(tok);
        };
        pad.PointerMoved += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) winMouseEvents++;
            string tok = "MOVE:" + NormId(e.Pointer.PointerId);
            if (recordWinSeq && (winSeq.Count == 0 || winSeq[winSeq.Count - 1] != tok)) winSeq.Add(tok);
            if (recordCancelSeq && (cancelSeq.Count == 0 || cancelSeq[cancelSeq.Count - 1] != tok)) cancelSeq.Add(tok);
        };
        pad.PointerCanceled += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) winMouseEvents++;
            canceledIds.Add(e.Pointer.PointerId);
            string tok = "CANCEL:" + NormId(e.Pointer.PointerId);
            if (recordCancelSeq) cancelSeq.Add(tok);
        };
        pad.PointerReleased += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) winMouseEvents++;
            releasedIds.Add(e.Pointer.PointerId);
            string tok = "UP:" + NormId(e.Pointer.PointerId);
            if (recordWinSeq) winSeq.Add(tok);
            if (recordCancelSeq) cancelSeq.Add(tok);
        };
        pad.Tapped += (s, e) => { tapCount++; gestSeq.Add("TAP"); gestTimes.Add((int)(sw.ElapsedMilliseconds - gestBaseTick)); };
        pad.DoubleTapped += (s, e) => { doubleTapCount++; gestSeq.Add("DOUBLE_TAP"); gestTimes.Add((int)(sw.ElapsedMilliseconds - gestBaseTick)); };
        pad.Holding += (s, e) =>
        {
            int rel = (int)(sw.ElapsedMilliseconds - gestBaseTick);
            if (e.HoldingState == Microsoft.UI.Input.HoldingState.Started) { holdStartCount++; holdStartMs = sw.ElapsedMilliseconds - pressTick; gestSeq.Add("HOLD_START"); gestTimes.Add(rel); }
            else if (e.HoldingState == Microsoft.UI.Input.HoldingState.Completed) { holdEndCount++; gestSeq.Add("HOLD_END"); gestTimes.Add(rel); }
        };
        pad.ManipulationStarted += (s, e) =>
        {
            manipStartCount++;
            manipStartIdx = gestSeq.Count;
            gestSeq.Add("MANIP_START");
            gestTimes.Add((int)(sw.ElapsedMilliseconds - gestBaseTick));
        };
        pad.ManipulationDelta += (s, e) =>
        {
            if (e.Cumulative.Translation.X > maxDragX) maxDragX = e.Cumulative.Translation.X;
            if (e.Cumulative.Scale > maxPinchScale) maxPinchScale = e.Cumulative.Scale;
        };
        pad.ManipulationCompleted += (s, e) =>
        {
            manipEndCount++;
            // Classify independently from actual WinUI cumulative scale vs translation, never from test-mode flags.
            bool isPinch = Math.Abs(e.Cumulative.Scale - 1.0) > 0.15;
            if (manipStartIdx >= 0 && manipStartIdx < gestSeq.Count && gestSeq[manipStartIdx] == "MANIP_START")
            {
                gestSeq[manipStartIdx] = isPinch ? "PINCH_START" : "DRAG_START";
            }
            gestSeq.Add(isPinch ? "PINCH_END" : "DRAG_END");
            gestTimes.Add((int)(sw.ElapsedMilliseconds - gestBaseTick));
            manipStartIdx = -1;
        };

        var recordings = new Dictionary<string, object?>();
        void AddRecEvent(List<Dictionary<string, object>> list, string kind, uint id, double x, double y, long tMs)
        {
            list.Add(new Dictionary<string, object> { ["k"] = kind, ["id"] = (int)id, ["x"] = Math.Round(x, 2), ["y"] = Math.Round(y, 2), ["t"] = (int)tMs });
        }

        // 1. Single tap
        gestSeq.Clear(); gestTimes.Clear();
        var tapRec = new List<Dictionary<string, object>>();
        long baseT = sw.ElapsedMilliseconds; gestBaseTick = baseT;
        var c0 = ToScreen(pad, 130, 100);
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT) });
        AddRecEvent(tapRec, "D", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(30);
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_UP) });
        AddRecEvent(tapRec, "U", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(120);
        bool tapOk = tapCount >= 1;
        recordings["tap"] = new Dictionary<string, object?> { ["events"] = tapRec, ["gestures"] = gestSeq.ToList(), ["gesture_times"] = gestTimes.ToList() };

        // 2. Double tap
        await Task.Delay(600);
        doubleTapCount = 0; gestSeq.Clear(); gestTimes.Clear();
        var dtRec = new List<Dictionary<string, object>>();
        baseT = sw.ElapsedMilliseconds; gestBaseTick = baseT;
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT) });
        AddRecEvent(dtRec, "D", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(25);
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_UP) });
        AddRecEvent(dtRec, "U", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(80);
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT) });
        AddRecEvent(dtRec, "D", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(25);
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_UP) });
        AddRecEvent(dtRec, "U", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(150);
        bool doubleTapOk = doubleTapCount >= 1;
        recordings["double_tap"] = new Dictionary<string, object?> { ["events"] = dtRec, ["gestures"] = gestSeq.ToList(), ["gesture_times"] = gestTimes.ToList() };

        // 3. Stationary hold (950 ms with 50 ms InjectTouchInput keep-alive updates so Windows holds the contact)
        await Task.Delay(100);
        tapCount = 0; holdStartCount = 0; holdEndCount = 0; holdStartMs = -1; gestSeq.Clear(); gestTimes.Clear();
        var holdRec = new List<Dictionary<string, object>>();
        baseT = sw.ElapsedMilliseconds; gestBaseTick = baseT;
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT) });
        AddRecEvent(holdRec, "D", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        for (int h = 0; h < 19; h++)
        {
            await Task.Delay(50);
            InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT) });
            AddRecEvent(holdRec, "M", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        }
        InjectTouchInput(1, new[] { MakeTouchContact(1, c0.X, c0.Y, PF_UP) });
        AddRecEvent(holdRec, "U", 1, 130, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(120);
        bool holdOk = holdStartCount >= 1 && holdEndCount >= 1 && tapCount == 0;
        recordings["hold"] = new Dictionary<string, object?> { ["events"] = holdRec, ["gestures"] = gestSeq.ToList(), ["gesture_times"] = gestTimes.ToList(), ["hold_ms"] = holdStartMs };

        // 4. Drag (+60 DIP right)
        tapCount = 0; manipStartCount = 0; manipEndCount = 0; maxDragX = 0.0; gestSeq.Clear(); gestTimes.Clear();
        var dragRec = new List<Dictionary<string, object>>();
        baseT = sw.ElapsedMilliseconds; gestBaseTick = baseT;
        var dStart = ToScreen(pad, 80, 100);
        InjectTouchInput(1, new[] { MakeTouchContact(1, dStart.X, dStart.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT) });
        AddRecEvent(dragRec, "D", 1, 80, 100, sw.ElapsedMilliseconds - baseT + 100);
        for (int s = 1; s <= 6; s++)
        {
            await Task.Delay(16);
            double dx = 80 + s * 10;
            var dp = ToScreen(pad, dx, 100);
            InjectTouchInput(1, new[] { MakeTouchContact(1, dp.X, dp.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT) });
            AddRecEvent(dragRec, "M", 1, dx, 100, sw.ElapsedMilliseconds - baseT + 100);
        }
        await Task.Delay(16);
        var dEnd = ToScreen(pad, 140, 100);
        InjectTouchInput(1, new[] { MakeTouchContact(1, dEnd.X, dEnd.Y, PF_UP) });
        AddRecEvent(dragRec, "U", 1, 140, 100, sw.ElapsedMilliseconds - baseT + 100);
        await Task.Delay(150);
        bool dragOk = manipStartCount >= 1 && manipEndCount >= 1 && maxDragX >= 40.0 && tapCount == 0;
        recordings["drag"] = new Dictionary<string, object?> { ["events"] = dragRec, ["gestures"] = gestSeq.ToList(), ["gesture_times"] = gestTimes.ToList(), ["drag_dx"] = Math.Round(maxDragX, 2) };

        // 5. Two-finger pinch (60 DIP -> 180 DIP => scale 3.0)
        pressedIds.Clear(); manipEndCount = 0; maxPinchScale = 1.0; gestSeq.Clear(); gestTimes.Clear();
        var pinchRec = new List<Dictionary<string, object>>();
        baseT = sw.ElapsedMilliseconds; gestBaseTick = baseT;
        var pa0 = ToScreen(pad, 100, 100);
        var pb0 = ToScreen(pad, 160, 100);
        if (!InjectTouchInput(2, new[] {
            MakeTouchContact(1, pa0.X, pa0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
            MakeTouchContact(2, pb0.X, pb0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
        })) throw new InvalidOperationException($"pinch down InjectTouchInput failed: {System.Runtime.InteropServices.Marshal.GetLastWin32Error()}");
        long pt0 = sw.ElapsedMilliseconds - baseT + 100;
        AddRecEvent(pinchRec, "D", 1, 100, 100, pt0);
        AddRecEvent(pinchRec, "D", 2, 160, 100, pt0);
        for (int s = 1; s <= 10; s++)
        {
            await Task.Delay(20);
            double ax = 100 - s * 6.0, bx = 160 + s * 6.0;
            var pa = ToScreen(pad, ax, 100);
            var pb = ToScreen(pad, bx, 100);
            if (!InjectTouchInput(2, new[] {
                MakeTouchContact(1, pa.X, pa.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
                MakeTouchContact(2, pb.X, pb.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
            })) throw new InvalidOperationException($"pinch move {s} InjectTouchInput failed: {System.Runtime.InteropServices.Marshal.GetLastWin32Error()}");
            long ptm = sw.ElapsedMilliseconds - baseT + 100;
            AddRecEvent(pinchRec, "M", 1, ax, 100, ptm);
            AddRecEvent(pinchRec, "M", 2, bx, 100, ptm);
        }
        await Task.Delay(20);
        var paE = ToScreen(pad, 40, 100);
        var pbE = ToScreen(pad, 220, 100);
        if (!InjectTouchInput(2, new[] {
            MakeTouchContact(1, paE.X, paE.Y, PF_UP),
            MakeTouchContact(2, pbE.X, pbE.Y, PF_UP),
        })) throw new InvalidOperationException($"pinch up InjectTouchInput failed: {System.Runtime.InteropServices.Marshal.GetLastWin32Error()}");
        long pte = sw.ElapsedMilliseconds - baseT + 100;
        AddRecEvent(pinchRec, "U", 1, 40, 100, pte);
        AddRecEvent(pinchRec, "U", 2, 220, 100, pte);
        await Task.Delay(200);
        bool pinchOk = pressedIds.Count >= 2 && maxPinchScale >= 1.8 && manipEndCount >= 1;
        recordings["pinch"] = new Dictionary<string, object?> { ["events"] = pinchRec, ["gestures"] = gestSeq.ToList(), ["gesture_times"] = gestTimes.ToList(), ["pinch_scale"] = Math.Round(maxPinchScale, 3) };

        // 5b. Dedicated main-window two-finger ordered sequence (DOWN:0, DOWN:1, MOVE:0, MOVE:1, UP:0, UP:1)
        idMap.Clear(); winSeq.Clear(); winMouseEvents = 0; recordWinSeq = true;
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pa0.X, pa0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
            MakeTouchContact(2, pb0.X, pb0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pa0.X + 4, pa0.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
            MakeTouchContact(2, pb0.X + 4, pb0.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pa0.X + 4, pa0.Y, PF_UP),
            MakeTouchContact(2, pb0.X + 4, pb0.Y, PF_UP),
        });
        await Task.Delay(120);
        recordWinSeq = false;

        // 6. Two-finger cancellation: cancel finger 1 while finger 2 stays active and releases cleanly
        canceledIds.Clear(); releasedIds.Clear(); idMap.Clear(); cancelSeq.Clear(); recordCancelSeq = true;
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pa0.X, pa0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
            MakeTouchContact(2, pb0.X, pb0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pa0.X, pa0.Y, PF_UP | PF_CANCELED),
            MakeTouchContact(2, pb0.X + 8, pb0.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(1, new[] { MakeTouchContact(2, pb0.X + 8, pb0.Y, PF_UP) });
        await Task.Delay(120);
        recordCancelSeq = false;
        bool cancelOk = canceledIds.Count >= 1 && releasedIds.Count >= 1;

        // 7. Pop-up two-finger delivery + pop-up two-finger cancellation (ordered sequence + zero duplicate mouse events)
        var popPressed = new HashSet<uint>();
        var popReleased = new HashSet<uint>();
        var popSeq = new List<string>();
        var popCancelSeq = new List<string>();
        bool recordPopCancel = false;
        var popIdMap = new Dictionary<uint, int>();
        int popMouseEvents = 0;
        string PopNormId(uint rawId)
        {
            if (!popIdMap.TryGetValue(rawId, out int idx)) { idx = popIdMap.Count; popIdMap[rawId] = idx; }
            return idx.ToString();
        }
        var popBorder = new Border
        {
            Width = 180,
            Height = 140,
            Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x40, 0x40, 0x50)),
        };
        popBorder.PointerPressed += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) popMouseEvents++;
            popPressed.Add(e.Pointer.PointerId);
            string tok = "DOWN:" + PopNormId(e.Pointer.PointerId);
            if (recordPopCancel) popCancelSeq.Add(tok); else popSeq.Add(tok);
        };
        popBorder.PointerMoved += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) popMouseEvents++;
            string tok = "MOVE:" + PopNormId(e.Pointer.PointerId);
            var target = recordPopCancel ? popCancelSeq : popSeq;
            if (target.Count == 0 || target[target.Count - 1] != tok) target.Add(tok);
        };
        popBorder.PointerCanceled += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) popMouseEvents++;
            string tok = "CANCEL:" + PopNormId(e.Pointer.PointerId);
            if (recordPopCancel) popCancelSeq.Add(tok);
        };
        popBorder.PointerReleased += (s, e) =>
        {
            if (e.Pointer.PointerDeviceType == Microsoft.UI.Input.PointerDeviceType.Mouse) popMouseEvents++;
            popReleased.Add(e.Pointer.PointerId);
            string tok = "UP:" + PopNormId(e.Pointer.PointerId);
            if (recordPopCancel) popCancelSeq.Add(tok); else popSeq.Add(tok);
        };
        var popup = new Microsoft.UI.Xaml.Controls.Primitives.Popup
        {
            XamlRoot = innerFrame.XamlRoot,
            HorizontalOffset = 40,
            VerticalOffset = 30,
            Child = popBorder,
            IsOpen = true,
        };
        popBorder.UpdateLayout();
        await Task.Delay(80);
        var pp1 = ToScreen(popBorder, 60, 70);
        var pp2 = ToScreen(popBorder, 120, 70);
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pp1.X, pp1.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
            MakeTouchContact(2, pp2.X, pp2.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pp1.X + 4, pp1.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
            MakeTouchContact(2, pp2.X + 4, pp2.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pp1.X + 4, pp1.Y, PF_UP),
            MakeTouchContact(2, pp2.X + 4, pp2.Y, PF_UP),
        });
        await Task.Delay(120);
        // Pop-up two-finger cancellation: cancel finger 1 while finger 2 stays active and releases cleanly
        popIdMap.Clear(); popCancelSeq.Clear(); recordPopCancel = true;
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pp1.X, pp1.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
            MakeTouchContact(2, pp2.X, pp2.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(2, new[] {
            MakeTouchContact(1, pp1.X, pp1.Y, PF_UP | PF_CANCELED),
            MakeTouchContact(2, pp2.X + 8, pp2.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT),
        });
        await Task.Delay(30);
        InjectTouchInput(1, new[] { MakeTouchContact(2, pp2.X + 8, pp2.Y, PF_UP) });
        await Task.Delay(120);
        recordPopCancel = false;
        popup.IsOpen = false;
        bool popupTwoFingerOk = popPressed.Count >= 2 && popReleased.Count >= 2;

        // 8. Real WinUI 3 ManipulationInertiaStarting/ManipulationDelta free inertia (exact velocity & 10 instants)
        var inertiaPad = new Border
        {
            Width = 260,
            Height = 200,
            Background = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 0x28, 0x28, 0x28)),
            ManipulationMode = Microsoft.UI.Xaml.Input.ManipulationModes.TranslateY |
                               Microsoft.UI.Xaml.Input.ManipulationModes.TranslateInertia,
        };
        var rawFree = new List<(double t, double y)>();
        double freeFlickVel = 0.0;
        bool inertiaStarted = false;
        bool freeSkippedSync = false;
        var inertiaSw = new System.Diagnostics.Stopwatch();
        inertiaPad.ManipulationInertiaStarting += (s, e) =>
        {
            e.TranslationBehavior.DesiredDeceleration = 0.002; // 2000 DIP/s^2
            inertiaStarted = true;
        };
        inertiaPad.ManipulationDelta += (s, e) =>
        {
            if (e.IsInertial && inertiaStarted)
            {
                // Skip the first inertial ManipulationDelta fired synchronously on touch-up
                // so the Stopwatch anchor and every sample share the periodic inertial tick clock.
                if (!freeSkippedSync)
                {
                    freeSkippedSync = true;
                    return;
                }
                double y = Math.Max(0.0, -e.Cumulative.Translation.Y);
                if (rawFree.Count == 0)
                {
                    freeFlickVel = Math.Max(0.0, -e.Velocities.Linear.Y * 1000.0);
                    inertiaSw.Restart();
                    rawFree.Add((0.0, y));
                }
                else
                {
                    rawFree.Add((inertiaSw.Elapsed.TotalMilliseconds, y));
                }
            }
        };
        host.Children.Clear();
        host.Children.Add(inertiaPad);
        inertiaPad.UpdateLayout();
        await Task.Delay(80);

        var freeTimes = new List<int>();
        var freeOffsets = new List<double>();
        var fi0 = ToScreen(inertiaPad, 130, 160);
        InjectTouchInput(1, new[] { MakeTouchContact(1, fi0.X, fi0.Y, PF_DOWN | PF_INRANGE | PF_INCONTACT) });
        for (int s = 1; s <= 5; s++)
        {
            await Task.Delay(16);
            var fp = ToScreen(inertiaPad, 130, 160 - s * 12);
            InjectTouchInput(1, new[] { MakeTouchContact(1, fp.X, fp.Y, PF_UPDATE | PF_INRANGE | PF_INCONTACT) });
        }
        var fiEnd = ToScreen(inertiaPad, 130, 100);
        InjectTouchInput(1, new[] { MakeTouchContact(1, fiEnd.X, fiEnd.Y, PF_UP) });
        await Task.Delay(950);
        for (int i = 0; i < 10 && rawFree.Count >= 10; i++)
        {
            int pick = (int)Math.Round(i * (rawFree.Count - 1) / 9.0);
            freeTimes.Add((int)Math.Round(rawFree[pick].t));
            freeOffsets.Add(Math.Round(rawFree[pick].y, 3));
        }

        // 9. Real WinUI 3 InteractionTracker unclamped boundary over-scroll bounce (10 real ValuesChanged instants)
        var bounceVisual = Microsoft.UI.Xaml.Hosting.ElementCompositionPreview.GetElementVisual(inertiaPad);
        var bounceOwner = new BounceTrackerOwner();
        var tracker = Microsoft.UI.Composition.Interactions.InteractionTracker.CreateWithOwner(bounceVisual.Compositor, bounceOwner);
        tracker.MinPosition = new System.Numerics.Vector3(0f, 0f, 0f);
        tracker.MaxPosition = new System.Numerics.Vector3(0f, 2000f, 0f);
        tracker.TryUpdatePosition(new System.Numerics.Vector3(0f, 2000f, 0f));
        await Task.Delay(50);

        var bounceTimes = new List<int>();
        var bounceOffsets = new List<double>();
        double bounceFlickVel = Math.Max(400.0, freeFlickVel);
        var bounceSw = System.Diagnostics.Stopwatch.StartNew();
        bounceOwner.Sw = bounceSw;
        bounceOwner.Recording = true;
        tracker.TryUpdatePositionWithAdditionalVelocity(new System.Numerics.Vector3(0f, (float)bounceFlickVel, 0f));
        await Task.Delay(800);
        bounceOwner.Recording = false;
        var rawBounce = bounceOwner.Samples;
        for (int i = 0; i < 10 && rawBounce.Count >= 10; i++)
        {
            int pick = (int)Math.Round(i * (rawBounce.Count - 1) / 9.0);
            bounceTimes.Add((int)Math.Round(rawBounce[pick].t));
            bounceOffsets.Add(Math.Round(rawBounce[pick].y, 3));
        }

        innerFrame.Children.Clear();
        foreach (var ch in prevChildren) innerFrame.Children.Add(ch);

        return new Dictionary<string, object?>
        {
            ["tap_ok"] = tapOk,
            ["double_tap_ok"] = doubleTapOk,
            ["hold_ok"] = holdOk,
            ["hold_ms"] = holdStartMs,
            ["drag_ok"] = dragOk,
            ["drag_max_x"] = Math.Round(maxDragX, 3),
            ["pinch_ok"] = pinchOk,
            ["pinch_max_scale"] = Math.Round(maxPinchScale, 3),
            ["cancel_ok"] = cancelOk,
            ["popup_two_finger_ok"] = popupTwoFingerOk,
            ["win_two_finger_seq"] = winSeq,
            ["win_mouse_events"] = winMouseEvents,
            ["popup_two_finger_seq"] = popSeq,
            ["popup_cancel_seq"] = popCancelSeq,
            ["popup_mouse_events"] = popMouseEvents,
            ["cancel_seq"] = cancelSeq,
            ["recordings"] = recordings,
            ["scrollable_height"] = 2000.0,
            ["free_flick_vel"] = Math.Round(freeFlickVel, 2),
            ["raw_free_count"] = rawFree.Count,
            ["free_times_ms"] = freeTimes,
            ["free_offsets"] = freeOffsets,
            ["bounce_flick_vel"] = Math.Round(bounceFlickVel, 2),
            ["raw_bounce_count"] = rawBounce.Count,
            ["bounce_times_ms"] = bounceTimes,
            ["bounce_offsets"] = bounceOffsets,
        };
    }

    private static async Task<Dictionary<string, object?>> ProbeAutomationPeersAsync(Grid innerFrame)
    {
        var prevChildren = innerFrame.Children.ToList();
        innerFrame.Children.Clear();
        var host = new StackPanel();
        innerFrame.Children.Add(host);

        var nameCases = new List<Dictionary<string, object?>>();
        string[] optExplicit = { "", "ExplicitName", "CustomLabel" };
        string[] optLabeled = { "", "LabelTarget" };
        string[] optHeader = { "", "HeaderText" };
        string[] optContent = { "", "ContentText" };
        string[] optTooltip = { "", "TipText" };

        // 100 real WinUI 3 name-precedence cases across Button, CheckBox, ToggleSwitch, and TextBox.
        string[] kinds = { "Button", "CheckBox", "ToggleSwitch", "TextBox" };
        int idx = 0;
        for (int k = 0; k < kinds.Length; k++)
        {
            string kind = kinds[k];
            for (int c = 0; c < 25; c++)
            {
                string exp = optExplicit[c % optExplicit.Length];
                string lbl = optLabeled[(c / 3) % optLabeled.Length];
                string hdr = optHeader[(c / 6) % optHeader.Length];
                string cnt = optContent[(c / 12) % optContent.Length];
                string tip = optTooltip[(c / 2) % optTooltip.Length];

                host.Children.Clear();
                TextBlock? labelTb = null;
                if (!string.IsNullOrEmpty(lbl))
                {
                    labelTb = new TextBlock { Text = $"{lbl}-{idx}" };
                    host.Children.Add(labelTb);
                }

                FrameworkElement el;
                string effHeader = "";
                string effContent = "";
                if (kind == "Button")
                {
                    var b = new Button();
                    if (!string.IsNullOrEmpty(cnt))
                    {
                        effContent = $"{cnt}-{idx}";
                        b.Content = effContent;
                    }
                    el = b;
                }
                else if (kind == "CheckBox")
                {
                    var cb = new CheckBox();
                    if (!string.IsNullOrEmpty(cnt))
                    {
                        effContent = $"{cnt}-{idx}";
                        cb.Content = effContent;
                    }
                    el = cb;
                }
                else if (kind == "ToggleSwitch")
                {
                    var ts = new ToggleSwitch();
                    if (!string.IsNullOrEmpty(hdr))
                    {
                        effHeader = $"{hdr}-{idx}";
                        ts.Header = effHeader;
                    }
                    el = ts;
                }
                else
                {
                    var tb = new TextBox();
                    if (!string.IsNullOrEmpty(hdr))
                    {
                        effHeader = $"{hdr}-{idx}";
                        tb.Header = effHeader;
                    }
                    el = tb;
                }

                string effExplicit = string.IsNullOrEmpty(exp) ? "" : $"{exp}-{idx}";
                string effLabeled = labelTb != null ? labelTb.Text : "";
                string effTooltip = string.IsNullOrEmpty(tip) ? "" : $"{tip}-{idx}";
                if (!string.IsNullOrEmpty(effExplicit))
                    Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(el, effExplicit);
                if (labelTb != null)
                    Microsoft.UI.Xaml.Automation.AutomationProperties.SetLabeledBy(el, labelTb);
                if (!string.IsNullOrEmpty(effTooltip))
                    ToolTipService.SetToolTip(el, effTooltip);

                host.Children.Add(el);
                innerFrame.UpdateLayout();
                var peer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(el);
                string winuiName = peer?.GetName() ?? "";

                nameCases.Add(new Dictionary<string, object?>
                {
                    ["id"] = idx,
                    ["control"] = kind,
                    ["explicit_name"] = effExplicit,
                    ["labeled_by"] = effLabeled,
                    ["header"] = effHeader,
                    ["content"] = effContent,
                    ["tooltip"] = effTooltip,
                    ["winui_name"] = winuiName,
                });
                idx++;
            }
        }

        // Real WinUI 3 metadata cases (LandmarkType, HeadingLevel, PositionInSet, SizeOfSet, Level, LiveSetting, HelpText, AutomationId).
        var metaSpecs = new (string Id, Microsoft.UI.Xaml.Automation.Peers.AutomationLandmarkType Landmark,
                             Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel Heading,
                             int Pos, int Size, int Level,
                             Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting Live,
                             string Help)[]
        {
            ("meta-nav", Microsoft.UI.Xaml.Automation.Peers.AutomationLandmarkType.Navigation, Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel.Level1, 1, 5, 1, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Off, "Nav help"),
            ("meta-main", Microsoft.UI.Xaml.Automation.Peers.AutomationLandmarkType.Main, Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel.Level2, 2, 5, 2, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Polite, "Main help"),
            ("meta-search", Microsoft.UI.Xaml.Automation.Peers.AutomationLandmarkType.Search, Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel.Level3, 3, 5, 3, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Assertive, "Search help"),
            ("meta-form", Microsoft.UI.Xaml.Automation.Peers.AutomationLandmarkType.Form, Microsoft.UI.Xaml.Automation.Peers.AutomationHeadingLevel.None, 4, 5, 1, Microsoft.UI.Xaml.Automation.Peers.AutomationLiveSetting.Off, ""),
        };
        var metadataCases = new List<Dictionary<string, object?>>();
        foreach (var ms in metaSpecs)
        {
            host.Children.Clear();
            var b = new Button { Content = ms.Id };
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(b, ms.Id);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetLandmarkType(b, ms.Landmark);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetHeadingLevel(b, ms.Heading);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetPositionInSet(b, ms.Pos);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetSizeOfSet(b, ms.Size);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetLevel(b, ms.Level);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetLiveSetting(b, ms.Live);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetHelpText(b, ms.Help);
            host.Children.Add(b);
            innerFrame.UpdateLayout();
            var peer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(b);
            metadataCases.Add(new Dictionary<string, object?>
            {
                ["automation_id"] = peer?.GetAutomationId() ?? "",
                ["landmark"] = peer != null ? peer.GetLandmarkType().ToString() : "",
                ["heading"] = peer != null ? peer.GetHeadingLevel().ToString() : "",
                ["position_in_set"] = peer?.GetPositionInSet() ?? -1,
                ["size_of_set"] = peer?.GetSizeOfSet() ?? -1,
                ["level"] = peer?.GetLevel() ?? -1,
                ["live_setting"] = peer != null ? peer.GetLiveSetting().ToString() : "",
                ["help_text"] = peer?.GetHelpText() ?? "",
            });
        }

        // Real WinUI 3 event & pattern log: Button Invoke, ToggleSwitch Toggle, TextBox Value, ListView Selection.
        var eventLog = new List<string>();
        host.Children.Clear();
        var evBtn = new Button { Content = "Go" };
        evBtn.Click += (_, _) => eventLog.Add("button:invoked");
        var evToggle = new ToggleSwitch { Header = "Sync" };
        evToggle.Toggled += (_, _) => eventLog.Add($"toggle:{(evToggle.IsOn ? "on" : "off")}");
        var evText = new TextBox { Header = "Input" };
        evText.TextChanged += (_, _) => eventLog.Add($"textbox:{evText.Text}");
        var evList = new ListView();
        evList.Items.Add("Item0");
        evList.Items.Add("Item1");
        evList.SelectionChanged += (_, _) => eventLog.Add($"listview:{evList.SelectedIndex}");
        host.Children.Add(evBtn);
        host.Children.Add(evToggle);
        host.Children.Add(evText);
        host.Children.Add(evList);
        innerFrame.UpdateLayout();
        await Task.Delay(30);

        var btnPeer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(evBtn);
        if (btnPeer?.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Invoke) is Microsoft.UI.Xaml.Automation.Provider.IInvokeProvider inv)
            inv.Invoke();
        await Task.Delay(20);
        var togPeer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(evToggle);
        if (togPeer?.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Toggle) is Microsoft.UI.Xaml.Automation.Provider.IToggleProvider tog)
        {
            tog.Toggle();
            await Task.Delay(15);
            tog.Toggle();
            await Task.Delay(15);
        }
        var txtPeer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(evText);
        if (txtPeer?.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.Value) is Microsoft.UI.Xaml.Automation.Provider.IValueProvider val)
        {
            val.SetValue("hello");
            await Task.Delay(15);
            val.SetValue("hello"); // no-op same value: must not raise a duplicate change
            await Task.Delay(15);
            val.SetValue("world");
            await Task.Delay(15);
        }
        else
        {
            evText.Text = "hello";
            await Task.Delay(15);
            evText.Text = "hello";
            await Task.Delay(15);
            evText.Text = "world";
            await Task.Delay(15);
        }
        evList.SelectedIndex = 0;
        await Task.Delay(15);
        evList.SelectedIndex = 0; // no-op same index
        await Task.Delay(15);
        evList.SelectedIndex = 1;
        await Task.Delay(30);

        innerFrame.Children.Clear();
        foreach (var ch in prevChildren) innerFrame.Children.Add(ch);

        return new Dictionary<string, object?>
        {
            ["name_cases"] = nameCases,
            ["metadata_cases"] = metadataCases,
            ["event_log"] = eventLog,
        };
    }

    private static async Task<Dictionary<string, object?>> ProbePopupFlyoutAsync(Grid innerFrame)
    {
        var prevChildren = innerFrame.Children.ToList();
        innerFrame.Children.Clear();
        var host = new Canvas { Width = 640, Height = 440 };
        var anchor = new Button { Content = "Anchor", Width = 100, Height = 36 };
        Canvas.SetLeft(anchor, 270);
        Canvas.SetTop(anchor, 200);
        host.Children.Add(anchor);
        innerFrame.Children.Add(host);
        innerFrame.UpdateLayout();
        await Task.Delay(30);

        var placements = new List<Dictionary<string, object?>>();
        var modes = new (string Name, Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode Mode)[]
        {
            ("Top", Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.Top),
            ("Bottom", Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.Bottom),
            ("Left", Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.Left),
            ("Right", Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.Right),
        };
        foreach (var m in modes)
        {
            var innerBtn = new Button { Content = "Inside", Width = 96, Height = 32 };
            var flyout = new Flyout { Content = innerBtn, Placement = m.Mode };
            var openedTcs = new TaskCompletionSource<bool>();
            var closedTcs = new TaskCompletionSource<bool>();
            flyout.Opened += (_, _) => openedTcs.TrySetResult(true);
            flyout.Closed += (_, _) => closedTcs.TrySetResult(true);
            flyout.ShowAt(anchor, new Microsoft.UI.Xaml.Controls.Primitives.FlyoutShowOptions { Placement = m.Mode });
            await Task.WhenAny(openedTcs.Task, Task.Delay(500));
            await Task.Delay(40);

            var aPt = anchor.TransformToVisual(null).TransformPoint(new Windows.Foundation.Point(0, 0));
            var fPt = innerBtn.TransformToVisual(null).TransformPoint(new Windows.Foundation.Point(0, 0));
            placements.Add(new Dictionary<string, object?>
            {
                ["mode"] = m.Name,
                ["anchor_left"] = (int)Math.Round(aPt.X),
                ["anchor_top"] = (int)Math.Round(aPt.Y),
                ["anchor_right"] = (int)Math.Round(aPt.X + anchor.ActualWidth),
                ["anchor_bottom"] = (int)Math.Round(aPt.Y + anchor.ActualHeight),
                ["flyout_left"] = (int)Math.Round(fPt.X),
                ["flyout_top"] = (int)Math.Round(fPt.Y),
                ["flyout_right"] = (int)Math.Round(fPt.X + innerBtn.ActualWidth),
                ["flyout_bottom"] = (int)Math.Round(fPt.Y + innerBtn.ActualHeight),
                ["opened"] = openedTcs.Task.IsCompleted,
            });
            flyout.Hide();
            await Task.WhenAny(closedTcs.Task, Task.Delay(500));
            await Task.Delay(25);
        }

        // Interaction & focus log: focus anchor -> open flyout -> focus moves inside -> hide -> closed fires -> focus returns.
        var focusEvents = new List<string>();
        anchor.Focus(FocusState.Programmatic);
        await Task.Delay(20);
        var focusBtn = new Button { Content = "FocusItem", Width = 96, Height = 32 };
        var focusFlyout = new Flyout { Content = focusBtn, Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.Bottom };
        var fOpenTcs = new TaskCompletionSource<bool>();
        var fCloseTcs = new TaskCompletionSource<bool>();
        focusFlyout.Opened += (_, _) => { focusEvents.Add("opened"); fOpenTcs.TrySetResult(true); };
        focusFlyout.Closed += (_, _) => { focusEvents.Add("closed"); fCloseTcs.TrySetResult(true); };
        focusFlyout.ShowAt(anchor);
        await Task.WhenAny(fOpenTcs.Task, Task.Delay(500));
        await Task.Delay(40);
        var focusedWhileOpen = Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(innerFrame.XamlRoot);
        bool focusMovedIn = ReferenceEquals(focusedWhileOpen, focusBtn) || !ReferenceEquals(focusedWhileOpen, anchor);
        focusFlyout.Hide();
        await Task.WhenAny(fCloseTcs.Task, Task.Delay(500));
        await Task.Delay(40);
        var focusedAfterClose = Microsoft.UI.Xaml.Input.FocusManager.GetFocusedElement(innerFrame.XamlRoot);
        bool focusReturned = ReferenceEquals(focusedAfterClose, anchor);

        innerFrame.Children.Clear();
        foreach (var ch in prevChildren) innerFrame.Children.Add(ch);

        return new Dictionary<string, object?>
        {
            ["placements"] = placements,
            ["focus_events"] = focusEvents,
            ["focus_moved_in"] = focusMovedIn,
            ["focus_returned"] = focusReturned,
        };
    }

    private static List<Dictionary<string, object?>> ProbeStandardCommands()
    {
        var list = new List<Dictionary<string, object?>>();
        foreach (Microsoft.UI.Xaml.Input.StandardUICommandKind kind in Enum.GetValues<Microsoft.UI.Xaml.Input.StandardUICommandKind>())
        {
            var cmd = new Microsoft.UI.Xaml.Input.StandardUICommand(kind);
            var keys = new List<Dictionary<string, object?>>();
            foreach (var ka in cmd.KeyboardAccelerators)
            {
                keys.Add(new Dictionary<string, object?>
                {
                    ["key"] = (int)ka.Key,
                    ["modifiers"] = (int)ka.Modifiers,
                });
            }
            double iconW = 0.0, iconH = 0.0;
            if (cmd.IconSource != null)
            {
                var icoEl = new Microsoft.UI.Xaml.Controls.IconSourceElement { IconSource = cmd.IconSource };
                icoEl.Measure(new Windows.Foundation.Size(double.PositiveInfinity, double.PositiveInfinity));
                iconW = Math.Round(icoEl.DesiredSize.Width, 2);
                iconH = Math.Round(icoEl.DesiredSize.Height, 2);
            }
            list.Add(new Dictionary<string, object?>
            {
                ["kind"] = (int)kind,
                ["name"] = kind.ToString(),
                ["has_icon"] = cmd.IconSource != null,
                ["icon_w"] = iconW,
                ["icon_h"] = iconH,
                ["keys"] = keys,
            });
        }
        return list;
    }
}

using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Microsoft.UI.Xaml;
using Microsoft.UI.Windowing;
using WinRT.Interop;

namespace Reference;

public partial class App
{
    private delegate IntPtr SettingProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam, nuint id, nuint data);
    [DllImport("comctl32.dll")] private static extern bool SetWindowSubclass(IntPtr hwnd, SettingProc proc, nuint id, nuint data);
    [DllImport("comctl32.dll")] private static extern bool RemoveWindowSubclass(IntPtr hwnd, SettingProc proc, nuint id);
    [DllImport("comctl32.dll")] private static extern IntPtr DefSubclassProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);

    // WinUI leaves the custom caption background to its application. Drive
    // that policy at the window boundary using the same per-test setting as
    // the SDK host. Neither process changes the desktop's DWM preferences.
    private static async Task CheckCaptionAccent(Window window, Microsoft.UI.Xaml.Controls.TitleBar bar,
                                                 Func<string, Task> save)
    {
        var hwnd = WindowNative.GetWindowHandle(window);
        var original = bar.Style;
        var accentStyle = (Style)Microsoft.UI.Xaml.Markup.XamlReader.Load(
            "<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' TargetType='TitleBar'>" +
            "<Setter Property='Background' Value='{ThemeResource AccentFillColorDefaultBrush}'/>" +
            "<Setter Property='Foreground' Value='{ThemeResource TextOnAccentFillColorPrimaryBrush}'/></Style>");
        bool colorPrevalence = false;
        int received = 0;
        Exception? failure = null;
        SettingProc proc = (h, message, wp, lp, id, data) =>
        {
            if (message == 0x001A && lp != IntPtr.Zero && Marshal.PtrToStringUni(lp) == "ImmersiveColorSet")
            {
                try
                {
                    bar.Style = colorPrevalence ? accentStyle : original;
                    ++received;
                }
                catch (Exception error) { failure = error; }
            }
            return DefSubclassProc(h, message, wp, lp);
        };
        if (!SetWindowSubclass(hwnd, proc, 1, 0)) throw new InvalidOperationException("No caption settings listener");
        try
        {
            foreach (bool enabled in new[] { true, false })
            {
                int before = received;
                colorPrevalence = enabled;
                if (SendMessageTimeoutW(hwnd, 0x001A, IntPtr.Zero, "ImmersiveColorSet", 2, 500, out _) == IntPtr.Zero ||
                    received != before + 1 || failure != null)
                    throw new InvalidOperationException("Caption setting was not applied", failure);
                await save(enabled ? "accent" : "plain");
            }
        }
        finally
        {
            if (!RemoveWindowSubclass(hwnd, proc, 1)) throw new InvalidOperationException("Caption listener removal failed");
            GC.KeepAlive(proc);
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct CaptionRect { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct BitmapInfo
    {
        public uint Size;
        public int Width, Height;
        public ushort Planes, Bits;
        public uint Compression, ImageBytes;
        public int XResolution, YResolution;
        public uint Used, Important;
    }

    [DllImport("user32.dll", EntryPoint = "PostMessageW")]
    private static extern bool PostCaptionMessage(IntPtr hwnd, uint message, IntPtr key, IntPtr point);

    [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr hwnd, out CaptionRect rect);
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] private static extern IntPtr GetDC(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern int ReleaseDC(IntPtr hwnd, IntPtr dc);
    [DllImport("gdi32.dll")] private static extern bool BitBlt(IntPtr target, int x, int y, int width, int height,
                                                               IntPtr source, int sx, int sy, uint mode);
    [DllImport("dwmapi.dll")] private static extern int DwmGetWindowAttribute(IntPtr hwnd, uint attr, out CaptionRect value, int size);
    [DllImport("gdi32.dll")] private static extern IntPtr CreateCompatibleDC(IntPtr dc);
    [DllImport("gdi32.dll")] private static extern bool DeleteDC(IntPtr dc);
    [DllImport("gdi32.dll")] private static extern IntPtr CreateDIBSection(IntPtr dc, ref BitmapInfo info, uint usage, out IntPtr bits, IntPtr section, uint offset);
    [DllImport("gdi32.dll")] private static extern IntPtr SelectObject(IntPtr dc, IntPtr obj);
    [DllImport("gdi32.dll")] private static extern bool DeleteObject(IntPtr obj);
    [DllImport("gdi32.dll")] private static extern bool GdiFlush();

    private static async Task<object> CaptureCaptionAsync(Window window, Microsoft.UI.Xaml.Controls.TitleBar control, string folder, string id)
    {
        var hwnd = WindowNative.GetWindowHandle(window);
        // SetTitleBar and ResizeClient post independent non-client layout changes.
        // Wait for the windowing API to publish its actual button reservation.
        var bar = window.AppWindow.TitleBar;
        for (int n = 0; n < 60 && (bar.RightInset <= 0 || bar.Height <= 0 || GetForegroundWindow() != hwnd); ++n)
            await Task.Delay(50);
        var origin = new WinPoint();
        if (!GetWindowRect(hwnd, out var r) || !ClientToScreen(hwnd, ref origin))
            throw new InvalidOperationException("Missing caption window or client origin");
        int inset = bar.RightInset;
        if (inset <= 0 || bar.Height <= 0)
            throw new InvalidOperationException($"Missing AppWindow caption reservation {inset}x{bar.Height}");
        // AppWindow can own the strip itself. In that case there is no DWM
        // button rectangle. Measure the reserved region from the client edge.
        if (DwmGetWindowAttribute(hwnd, 5, out var buttons, Marshal.SizeOf<CaptionRect>()) < 0 ||
            buttons.Left >= buttons.Right || buttons.Top >= buttons.Bottom)
        {
            int edge = origin.X - r.Left + window.AppWindow.ClientSize.Width;
            buttons = new CaptionRect { Left = edge - inset, Right = edge, Top = origin.Y - r.Top,
                                        Bottom = origin.Y - r.Top + bar.Height };
        }
        int width = r.Right - r.Left, height = r.Bottom - r.Top;
        await SaveCaptionFrameAsync(hwnd, r, folder, id);
        var presentations = new System.Collections.Generic.List<object>();
        var original = control.Content;
        var originalPresenter = window.AppWindow.Presenter;
        foreach (string mode in new[] { "standard", "tablet", "standard", "tall", "fullscreen", "tall" })
        {
            // The Windows contract uses the expanded TitleBar for touch even
            // without an editor. An empty content host requests that WinUI height.
            bool full = mode == "fullscreen";
            if (full)
            {
                // The custom non-client extension retains a one-pixel top frame
                // even after its XAML control collapses. Release both before
                // handing the entire monitor to the fullscreen presenter.
                window.SetTitleBar(null);
                window.ExtendsContentIntoTitleBar = false;
                control.Visibility = Visibility.Collapsed;
                window.AppWindow.SetPresenter(AppWindowPresenterKind.FullScreen);
            }
            else
            {
                if (window.AppWindow.Presenter.Kind == AppWindowPresenterKind.FullScreen)
                {
                    window.AppWindow.SetPresenter(originalPresenter);
                    window.ExtendsContentIntoTitleBar = true;
                }
                control.Visibility = Visibility.Visible;
                control.Content = mode == "tall" ? original : mode == "tablet" ? new Microsoft.UI.Xaml.Controls.Grid() : null;
                window.SetTitleBar(control);
            }
            await Task.Delay(350);
            if (!GetWindowRect(hwnd, out var bounds) || (!full && !bounds.Equals(r)) ||
                full != (window.AppWindow.Presenter.Kind == AppWindowPresenterKind.FullScreen))
                throw new InvalidOperationException($"Wrong caption presenter or restored geometry at {mode}");
            int strip = full ? 0 : (int)Math.Round(control.ActualHeight);
            if (strip != (full ? 0 : mode == "standard" ? 32 : 48))
                throw new InvalidOperationException($"Unexpected {mode} TitleBar height {strip}");
            string name = id + "-" + presentations.Count;
            await SaveCaptionFrameAsync(hwnd, bounds, folder, name);
            presentations.Add(new { mode, strip, name, width = bounds.Right - bounds.Left, height = bounds.Bottom - bounds.Top });
        }
        var presenter = (OverlappedPresenter)window.AppWindow.Presenter;
        var transitions = new System.Collections.Generic.List<string>();
        foreach (var state in new[] { OverlappedPresenterState.Maximized, OverlappedPresenterState.Restored })
        {
            var pt = new WinPoint { X = 210, Y = 22 };
            if (!ClientToScreen(hwnd, ref pt) || GetForegroundWindow() != hwnd ||
                !PostCaptionMessage(hwnd, 0xA3, (IntPtr)2, (IntPtr)((pt.Y << 16) | (pt.X & 65535))))
                throw new InvalidOperationException("Caption double click failed");
            for (int n = 0; n < 40 && presenter.State != state; ++n) await Task.Delay(50);
            if (presenter.State != state) throw new InvalidOperationException($"Expected caption state {state}");
            transitions.Add(presenter.State.ToString());
            await Task.Delay(150);
        }
        var moves = await Script.DragCaptionAsync(window);
        bool maximized = transitions[0] == "Maximized";
        return new { width, height, inset, x = origin.X - r.Left, y = origin.Y - r.Top, buttons = new[] { buttons.Left, buttons.Top, buttons.Right, buttons.Bottom },
                     presentations, moves, transitions, maximized, restored = presenter.State == OverlappedPresenterState.Restored };
    }

    private static async Task SaveCaptionFrameAsync(IntPtr hwnd, CaptionRect r, string folder, string id)
    {
        int width = r.Right - r.Left, height = r.Bottom - r.Top;
        int count = checked(width * height * 4);
        var pixels = new byte[count];
        var info = new BitmapInfo { Size = (uint)Marshal.SizeOf<BitmapInfo>(), Width = width,
                                    Height = -height, Planes = 1, Bits = 32 };
        IntPtr dc = CreateCompatibleDC(IntPtr.Zero);
        if (dc == IntPtr.Zero) throw new InvalidOperationException("Caption DC allocation failed");
        IntPtr bitmap = IntPtr.Zero, previous = IntPtr.Zero;
        try
        {
            bitmap = CreateDIBSection(dc, ref info, 0, out var bits, IntPtr.Zero, 0);
            if (bitmap == IntPtr.Zero || bits == IntPtr.Zero) throw new InvalidOperationException("Caption bitmap unavailable");
            previous = SelectObject(dc, bitmap);
            // Capture the composed window. PrintWindow omits the system glyphs
            // when the client extends into the non-client area.
            if (previous == IntPtr.Zero || GetForegroundWindow() != hwnd ||
                DwmGetWindowAttribute(hwnd, 9, out var visible, Marshal.SizeOf<CaptionRect>()) < 0)
                throw new InvalidOperationException("Caption window unavailable");
            var next = new byte[count];
            for (int same = 0, tries = 0; same < 2; ++tries)
            {
                if (tries == 50) throw new InvalidOperationException("Hosted caption did not settle");
                if (tries > 0) await Task.Delay(60);
                if (GetForegroundWindow() != hwnd || !GetWindowRect(hwnd, out var current) || !current.Equals(r))
                    throw new InvalidOperationException("Caption moved during capture");
                var screen = GetDC(IntPtr.Zero);
                if (screen == IntPtr.Zero) throw new InvalidOperationException("Missing display DC");
                try
                {
                    if (!BitBlt(dc, visible.Left - r.Left, visible.Top - r.Top, visible.Right - visible.Left,
                                visible.Bottom - visible.Top, screen, visible.Left, visible.Top, 0xCC0020) ||
                        !GdiFlush() || GetForegroundWindow() != hwnd)
                        throw new InvalidOperationException("Whole-window capture failed");
                }
                finally { ReleaseDC(IntPtr.Zero, screen); }
                Marshal.Copy(bits, next, 0, count);
                same = tries > 0 && next.AsSpan().SequenceEqual(pixels) ? same + 1 : 0;
                (pixels, next) = (next, pixels);
            }
        }
        finally
        {
            if (previous != IntPtr.Zero) SelectObject(dc, previous);
            if (bitmap != IntPtr.Zero) DeleteObject(bitmap);
            DeleteDC(dc);
        }
        File.WriteAllBytes(Path.Combine(folder, id + ".window.bgra"), pixels);
    }
}

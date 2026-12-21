using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices.WindowsRuntime;
using System.Threading.Tasks;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.System;
using Windows.UI;

namespace Reference;

public partial class App
{
    private static async Task<object> CaptureDialog(Window window, Grid canvas, string folder, CaseSpec spec,
                                                   ElementTheme theme, FlowDirection flow, Color? contrastGround)
    {
        var props = spec.Properties ?? throw new InvalidOperationException(spec.Id);
        string Text(string key) => props.TryGetValue(key, out var prop) ? prop.GetString() ?? "" : "";
        FontFamily Family(bool heading = false) => Text("FontFamily") == "Selawik"
            ? new FontFamily(heading ? "ms-appx:///fonts/selawksb.ttf#Selawik" : "ms-appx:///fonts/selawk.ttf#Selawik")
            : new FontFamily(Text("FontFamily"));
        var frame = new Grid { Width = spec.Frame.Width, Height = spec.Frame.Height, RequestedTheme = theme };
        Color ground = contrastGround ?? (theme == ElementTheme.Dark ? Color.FromArgb(255, 32, 32, 32) :
            Color.FromArgb(255, 243, 243, 243));
        frame.Background = new SolidColorBrush(ground);
        var opener = new Button { Content = "Open", Opacity = 0 };
        ContentDialog Create() => new ContentDialog {
            RequestedTheme = theme, FlowDirection = flow, FontFamily = Family(),
            Title = props.ContainsKey("Title") ? Text("Title") : null, Content = Text("Content"), PrimaryButtonText = Text("PrimaryButtonText"),
            SecondaryButtonText = Text("SecondaryButtonText"), CloseButtonText = Text("CloseButtonText"),
            DefaultButton = ParseEnum<ContentDialogButton>(spec.Id, "DefaultButton", Text("DefaultButton")),
            FullSizeDesired = props["FullSizeDesired"].GetBoolean(),
            IsSecondaryButtonEnabled = !props.TryGetValue("IsSecondaryButtonEnabled", out var enabled) || enabled.GetBoolean()
        };
        // The template sets ContentControlThemeFontFamily locally on the
        // title and body, overriding the font requested by the case.
        void ApplyFont(DependencyObject node)
        {
            if (node is ContentControl { Name: "Title" } or Button)
                ((Control)node).FontFamily = Family(node is not Button);
            if (node is ContentPresenter { Name: "Content" } body)
                body.FontFamily = Family();
            for (int i = 0; i < VisualTreeHelper.GetChildrenCount(node); ++i)
                ApplyFont(VisualTreeHelper.GetChild(node, i));
        }
        var dialog = Create();
        if (props.ContainsKey("Name")) AutomationProperties.SetName(dialog, Text("Name"));
        var trace = new List<string>();
        var opened = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        var closed = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        bool deferClick = false, deferClosing = false;
        TaskCompletionSource<bool>? resumed = null;
        void Click(ContentDialog sender, ContentDialogButtonClickEventArgs args, string name)
        {
            trace.Add(name);
            if (!deferClick) return;
            deferClick = false;
            var deferral = args.GetDeferral();
            if (!sender.DispatcherQueue.TryEnqueue(() => {
                args.Cancel = true;
                trace.Add("click-cancel");
                deferral.Complete();
                resumed?.TrySetResult(true);
            })) throw new InvalidOperationException("Cannot complete click deferral");
        }
        var visible = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        dialog.Opened += (_, _) => visible.TrySetResult(true);
        canvas.Children.Clear();
        canvas.Children.Add(opener);
        canvas.Children.Add(frame);
        frame.Children.Add(dialog);
        canvas.UpdateLayout();
        if (!opener.Focus(FocusState.Keyboard)) throw new InvalidOperationException("Cannot focus opener");
        var show = dialog.ShowAsync(ContentDialogPlacement.InPlace).AsTask();
        var timeout = TimeSpan.FromSeconds(5);
        try
        {
            await visible.Task.WaitAsync(timeout);
            ApplyFont(dialog);
            frame.UpdateLayout();
            bool hidden = spec.State == "DialogHidden";
            if (hidden)
            {
                dialog.Hide();
                await show.WaitAsync(timeout);
                // Keep the in-place host at the frame origin after Hide collapses
                // LayoutRoot. Otherwise the retained Container starts at the centre.
                dialog.HorizontalAlignment = HorizontalAlignment.Left;
                dialog.VerticalAlignment = VerticalAlignment.Top;
            }
            else if (!string.IsNullOrEmpty(spec.State))
            {
                await ApplyVisualStateAsync(spec.Id, dialog, spec.State, false, spec.StoryboardTimeoutMs);
            }
            frame.UpdateLayout();
            string showing = Enumerable.Range(0, VisualTreeHelper.GetChildrenCount(dialog))
                .Select(i => VisualTreeHelper.GetChild(dialog, i)).OfType<FrameworkElement>()
                .SelectMany(root => VisualStateManager.GetVisualStateGroups(root))
                .Single(group => group.Name == "DialogShowingStates").CurrentState.Name;
            var bitmap = new RenderTargetBitmap();
            int width = (int)Math.Round(spec.Frame.Width * spec.Scale);
            int height = (int)Math.Round(spec.Frame.Height * spec.Scale);
            byte[] pixels = [];
            for (int same = 0, tries = 0; same < 3; ++tries)
            {
                if (tries == 40) throw new InvalidOperationException(spec.Id + " did not settle");
                await bitmap.RenderAsync(frame, width, height);
                byte[] next = (await bitmap.GetPixelsAsync()).ToArray();
                same = next.AsSpan().SequenceEqual(pixels) ? same + 1 : 0;
                pixels = next;
                await Task.Delay(40);
            }
            string file = spec.Id + ".bgra";
            File.WriteAllBytes(Path.Combine(folder, file), pixels);
            var layout = Dump.DumpLayout(frame);
            // ContentDialog_Partial.cpp sets the Window provider and its accessible
            // name on the popup. The in-place template owns the measured button bounds.
            var inlinePeers = hidden ? null : Dump.DumpAutomation(frame, dialog);
            AutomationNode? automation = null;
            bool modal = false;
            if (!hidden)
            {
                dialog.Hide();
                await show.WaitAsync(timeout);
                frame.Children.Clear();
                if (!opener.Focus(FocusState.Keyboard)) throw new InvalidOperationException("Cannot refocus opener");
                dialog = Create();
                dialog.XamlRoot = canvas.XamlRoot;
                if (props.ContainsKey("Name")) AutomationProperties.SetName(dialog, Text("Name"));
                dialog.PrimaryButtonClick += (s, a) => Click(s, a, "primary");
                dialog.SecondaryButtonClick += (s, a) => Click(s, a, "secondary");
                dialog.CloseButtonClick += (s, a) => Click(s, a, "close");
                dialog.Opened += (_, _) => { trace.Add("opened"); opened.TrySetResult(true); };
                dialog.Closing += (sender, args) => {
                    trace.Add("closing-" + args.Result);
                    if (!deferClosing) return;
                    deferClosing = false;
                    var deferral = args.GetDeferral();
                    if (!sender.DispatcherQueue.TryEnqueue(() => {
                        args.Cancel = true;
                        trace.Add("closing-cancel");
                        deferral.Complete();
                        resumed?.TrySetResult(true);
                    })) throw new InvalidOperationException("Cannot complete closing deferral");
                };
                dialog.Closed += (_, args) => { trace.Add("closed-" + args.Result); closed.TrySetResult(true); };
                // Opened can precede focus transfer from the owner. Observe the
                // routed event without choosing a button on WinUI's behalf.
                var entered = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
                dialog.GotFocus += (_, _) => entered.TrySetResult(true);
                show = dialog.ShowAsync().AsTask();
                await opened.Task.WaitAsync(timeout);
                if (spec.Script is { Count: > 0 }) await entered.Task.WaitAsync(timeout);
                ApplyFont(dialog);
                dialog.UpdateLayout();
                var popup = VisualTreeHelper.GetOpenPopupsForXamlRoot(canvas.XamlRoot)
                    .Single(p => p.IsOpen && AutomationProperties.GetIsDialog(p));
                var peer = FrameworkElementAutomationPeer.CreatePeerForElement(popup);
                modal = peer?.GetPattern(PatternInterface.Window) is IWindowProvider provider && provider.IsModal;
                automation = Dump.DumpAutomation(popup, popup);
                if (!dialog.IsSecondaryButtonEnabled)
                {
                    static IEnumerable<AutomationPeer> Descendants(AutomationPeer root)
                    {
                        var children = root.GetChildren();
                        if (children == null) yield break;
                        foreach (var child in children)
                        {
                            yield return child;
                            foreach (var nested in Descendants(child)) yield return nested;
                        }
                    }
                    var disabled = Descendants(peer!).Single(p => p.GetAutomationControlType() == AutomationControlType.Button &&
                        p.GetName() == dialog.SecondaryButtonText);
                    var invoke = (IInvokeProvider)disabled.GetPattern(PatternInterface.Invoke);
                    var focused = FocusManager.GetFocusedElement(canvas.XamlRoot);
                    int before = trace.Count;
                    try
                    {
                        invoke.Invoke();
                        throw new InvalidOperationException("Disabled secondary action accepted Invoke");
                    }
                    catch (Exception error) when (error.HResult == unchecked((int)0x80040200)) // UIA_E_ELEMENTNOTENABLED
                    {
                        if (trace.Count != before || closed.Task.IsCompleted ||
                            !ReferenceEquals(focused, FocusManager.GetFocusedElement(canvas.XamlRoot)))
                            throw new InvalidOperationException("Disabled Invoke changed the dialog");
                        trace.Add("invoke-disabled");
                    }
                }
            }
            void Focus()
            {
                var current = FocusManager.GetFocusedElement(canvas.XamlRoot);
                trace.Add("focus-" + (ReferenceEquals(current, opener) ? "opener" : ReferenceEquals(current, dialog) ? "dialog" :
                    current is FrameworkElement el ? el.Name : "none"));
            }
            if (spec.Script is { Count: > 0 })
            {
                Focus();
                foreach (var step in spec.Script)
                {
                    if (closed.Task.IsCompleted) throw new InvalidOperationException(spec.Id + " closed early");
                    deferClick = step.Action == "cancel-click";
                    deferClosing = step.Action == "cancel-closing";
                    if (!deferClick && !deferClosing && step.Action != "key")
                        throw new InvalidOperationException(step.Action);
                    resumed = step.Action == "key" ? null :
                        new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
                    var key = step.Key switch {
                        "Enter" => VirtualKey.Enter, "Escape" => VirtualKey.Escape,
                        "Tab" => VirtualKey.Tab, "Left" => VirtualKey.Left, "Right" => VirtualKey.Right,
                        "Space" => VirtualKey.Space, _ => throw new InvalidOperationException(step.Key)
                    };
                    Script.SendKeyChord(WinRT.Interop.WindowNative.GetWindowHandle(window), (ushort)key, false,
                        "dialog", shift: step.Modifiers?.Contains("Shift") == true);
                    if ((key is VirtualKey.Enter or VirtualKey.Space or VirtualKey.Escape) && step.Action == "key")
                        await show.WaitAsync(timeout);
                    if (resumed != null) await resumed.Task.WaitAsync(timeout);
                    await Task.Delay(100);
                    Focus();
                }
                if (!closed.Task.IsCompleted) throw new InvalidOperationException(spec.Id + " did not close");
                trace.Add("result-" + await show.WaitAsync(timeout));
            }
            return new { id = spec.Id, control = spec.CaseGroup, xaml_control = spec.Control,
                theme = spec.Theme, scale = spec.Scale, flow_direction = spec.FlowDirection,
                logical_width = frame.ActualWidth, logical_height = frame.ActualHeight, width = bitmap.PixelWidth,
                height = bitmap.PixelHeight, file, state = spec.State, layout, automation, inlinePeers, modal, showing,
                script_log = trace.ToArray() };
        }
        finally
        {
            if (!show.IsCompleted) dialog.Hide();
            await show.WaitAsync(timeout);
            canvas.Children.Clear();
        }
    }
}

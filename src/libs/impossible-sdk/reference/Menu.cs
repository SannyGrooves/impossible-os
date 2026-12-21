using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices.WindowsRuntime;
using System.Threading.Tasks;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media.Imaging;

namespace Reference;

public partial class App
{
    private static async Task<MenuFlyoutItemBase> MenuRow(CaseSpec row, double scale, bool dark)
    {
        var properties = row.Properties ?? new();
        string label = properties.TryGetValue("Text", out var text) ? text.GetString() ?? "" : "";
        bool check = properties.TryGetValue("IsChecked", out var bit) && bit.GetBoolean();
        IconElement? icon = properties.ContainsKey("Icon")
            ? new ImageIcon { Source = await LoadCaptionIcon("Calculator", scale, dark) } : null;
        MenuFlyoutItemBase item = row.Control switch
        {
            "MenuFlyoutItem" => new MenuFlyoutItem { Text = label, Icon = icon },
            "ToggleMenuFlyoutItem" => new ToggleMenuFlyoutItem { Text = label, IsChecked = check, Icon = icon },
            "RadioMenuFlyoutItem" => new RadioMenuFlyoutItem { Text = label, IsChecked = check, Icon = icon },
            "MenuFlyoutSubItem" => new MenuFlyoutSubItem { Text = label, Icon = icon,
                Items = { new MenuFlyoutItem { Text = "Child" }, new MenuFlyoutItem { Text = "Other" } } },
            "SplitMenuFlyoutItem" => new SplitMenuFlyoutItem { Text = label, Icon = icon,
                Items = { new MenuFlyoutItem { Text = "Child" }, new MenuFlyoutItem { Text = "Other" } } },
            "MenuFlyoutSeparator" => new MenuFlyoutSeparator(),
            _ => throw new InvalidOperationException(row.Control)
        };
        if (properties.TryGetValue("AccessKey", out var access))
            item.AccessKey = access.GetString() ?? "";
        item.FontFamily = new FontFamily("Selawik");
        if (properties.TryGetValue("IsEnabled", out var enabled)) item.IsEnabled = enabled.GetBoolean();
        if (properties.TryGetValue("KeyboardAcceleratorTextOverride", out var hint) && item is MenuFlyoutItem command)
        {
            command.KeyboardAcceleratorTextOverride = hint.GetString();
            // The presenter measures the shortcut to establish a shared minimum
            // before Opened. Apply the case font before that first measurement.
            var caption = new Style(typeof(TextBlock)) {
                BasedOn = (Style)Current.Resources["CaptionTextBlockStyle"]
            };
            caption.Setters.Add(new Setter(TextBlock.FontFamilyProperty, command.FontFamily));
            command.Resources["CaptionTextBlockStyle"] = caption;
        }
        return item;
    }

    private sealed class MenuEvents
    {
        internal readonly List<int[]> Trace = new();
        internal int Step, Clicks, Last;
        internal readonly TaskCompletionSource<bool> Returned = new(TaskCreationOptions.RunContinuationsAsynchronously);

        internal void Observe(MenuFlyoutItemBase item, int slot)
        {
            item.GotFocus += (_, e) => { if (ReferenceEquals(e.OriginalSource, item)) Trace.Add(new[] { -1, slot, Step }); };
            if (item is MenuFlyoutItem command)
                command.Click += (_, _) => { Clicks++; Last = slot; Trace.Add(new[] { -2, slot, Step }); };
        }

        internal MenuEvents(Button anchor, MenuFlyout menu)
        {
            anchor.GotFocus += (_, _) =>
            {
                Trace.Add(new[] { -1, 0, Step });
                if (Step > 0) Returned.TrySetResult(true);
            };
            for (int i = 0; i < menu.Items.Count; ++i)
            {
                Observe(menu.Items[i], i + 1);
                if (menu.Items[i] is MenuFlyoutSubItem sub)
                    for (int j = 0; j < sub.Items.Count; ++j)
                        Observe(sub.Items[j], 101 + j);
            }
        }
    }

    private static async Task<List<int[]>> MenuScript(Window window, Button anchor, MenuFlyout menu,
        CaseSpec spec, Task closed, MenuEvents events)
    {
        async Task WaitForDismissal()
        {
            try { await Task.WhenAll(closed, events.Returned.Task).WaitAsync(TimeSpan.FromSeconds(5)); }
            catch (TimeoutException ex)
            {
                string trace = System.Text.Json.JsonSerializer.Serialize(events.Trace);
                throw new TimeoutException($"{spec.Id} dismissal incomplete (closed={closed.IsCompleted}, focus={events.Returned.Task.IsCompleted}) at step {events.Step}, events {trace}", ex);
            }
        }

        void Sample()
        {
            var current = FocusManager.GetFocusedElement(anchor.XamlRoot);
            int focus = ReferenceEquals(current, anchor) ? 0 : -1;
            for (int i = 0; i < menu.Items.Count; ++i)
            {
                if (ReferenceEquals(current, menu.Items[i])) focus = i + 1;
                if (menu.Items[i] is MenuFlyoutSubItem sub)
                    for (int j = 0; j < sub.Items.Count; ++j)
                        if (ReferenceEquals(current, sub.Items[j])) focus = 101 + j;
            }
            events.Trace.Add(new[] { focus, events.Clicks, events.Last });
            ++events.Step;
        }
        if (!ReferenceEquals(FocusManager.GetFocusedElement(anchor.XamlRoot), menu.Items[0]) && !menu.Items[0].Focus(FocusState.Keyboard)) throw new InvalidOperationException("No initial menu focus");
        Sample();
        foreach (var step in spec.Script!)
        {
            if (!closed.IsCompleted && step.Action == "menu_access_n")
            {
                var item = menu.Items.OfType<MenuFlyoutItem>().Single(item => item.AccessKey == "N");
                int invocations = 0;
                item.AccessKeyInvoked += (_, _) => ++invocations;
                await Script.InvokeMenuAccessNAsync(window, item);
                await WaitForDismissal();
                if (invocations != 1 || events.Clicks != 1)
                    throw new InvalidOperationException($"{spec.Id} observed {invocations} access invocations and {events.Clicks} clicks");
                Sample();
                continue;
            }
            if (!closed.IsCompleted && (step.Action == "submenu_hover" || step.Action == "submenu_click") &&
                menu.Items.Last() is MenuFlyoutSubItem sub)
            {
                await Script.OpenSubmenuAsync(window, anchor, sub, menu.Items[menu.Items.Count - 2], step.Action == "submenu_click");
                Sample();
                continue;
            }
            if (closed.IsCompleted || !step.UseFocused || step.Action != "key_press")
                throw new InvalidOperationException("Menu script requires an open popup and focused key presses");
            Script.SendMenuKey(window, step.Key);
            await Task.Delay(250);
            if (closed.IsCompleted) await WaitForDismissal();
            Sample();
        }
        await WaitForDismissal();
        return events.Trace;
    }

    private static async Task<object> CaptureMenu(Window window, Grid canvas, string folder, CaseSpec spec,
                                                  ElementTheme theme, FlowDirection flow)
    {
        canvas.Children.Clear();
        var anchor = new Button { Content = "Menu", RequestedTheme = theme, FlowDirection = flow,
            HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center,
            IsHoldingEnabled = true, IsRightTapEnabled = true };
        canvas.Children.Add(anchor);
        canvas.UpdateLayout();
        var menu = new MenuFlyout();
        foreach (var row in spec.Children ?? throw new InvalidOperationException("Menu rows required"))
        {
            var item = await MenuRow(row, spec.Scale, anchor.ActualTheme == ElementTheme.Dark);
            item.FlowDirection = flow;
            menu.Items.Add(item);
        }
        // WinUI looks for access keys in the root before entering access mode.
        // The opener owns the flyout and exposes a distinct key at the root.
        if (menu.Items.Any(item => !string.IsNullOrEmpty(item.AccessKey)))
        {
            anchor.AccessKey = "M";
            anchor.IsAccessKeyScope = true;
            anchor.Flyout = menu;
        }
        if (menu.Items.Count == 0) throw new InvalidOperationException("Empty menu");
        var opened = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        var closed = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        menu.Opened += (_, _) => opened.TrySetResult(true);
        menu.Closed += (_, _) => closed.TrySetResult(true);
        var previousFlow = canvas.FlowDirection;
        canvas.FlowDirection = flow;
        canvas.UpdateLayout();
        using var pointer = new Script.MenuPointer(window, canvas);
        await Task.Delay(80);
        anchor.Focus(FocusState.Keyboard);
        var events = spec.Script is { Count: > 0 } ? new MenuEvents(anchor, menu) : null;
        bool touch = spec.State == "DefaultPadding";
        int requests = 0;
        try
        {
            if (touch)
            {
                anchor.AddHandler(UIElement.ContextRequestedEvent,
                    new Windows.Foundation.TypedEventHandler<UIElement, ContextRequestedEventArgs>((_, _) => ++requests), true);
                anchor.ContextFlyout = menu;
                await Script.HoldMenuAsync(window, anchor);
            }
            else if (events != null) menu.ShowAt(anchor, new FlyoutShowOptions { Placement = FlyoutPlacementMode.Bottom });
            else menu.ShowAt(anchor);
            await opened.Task.WaitAsync(TimeSpan.FromSeconds(5));
            if (touch && requests != 1) throw new InvalidOperationException($"Expected one hold request, got {requests}");
            DependencyObject? parent = menu.Items[0];
            while (parent != null && parent is not MenuFlyoutPresenter) parent = VisualTreeHelper.GetParent(parent);
            if (parent is not MenuFlyoutPresenter presenter) throw new InvalidOperationException("Missing open presenter");
            presenter.RequestedTheme = theme;
            // WORKAROUND: RenderTargetBitmap clips a scaled RTL capture root
            // at its unscaled right edge. Keep the capture coordinate system
            // physical and apply flow to the entire pinned Border template.
            presenter.FlowDirection = FlowDirection.LeftToRight;
            presenter.ApplyTemplate();
            if (VisualTreeHelper.GetChild(presenter, 0) is not Border chrome)
                throw new InvalidOperationException("Expected the WinUI menu presenter Border");
            chrome.FlowDirection = flow;
            presenter.MaxWidth = spec.Frame.Width;
            presenter.MaxHeight = spec.Frame.Height;
            presenter.UpdateLayout();
            await Task.Delay(100);
            bool awaited = false;
            if (spec.State == "SubMenuOpened")
            {
                var peer = Microsoft.UI.Xaml.Automation.Peers.FrameworkElementAutomationPeer.CreatePeerForElement(menu.Items[0]);
                var provider = (Microsoft.UI.Xaml.Automation.Provider.IExpandCollapseProvider)
                    peer.GetPattern(Microsoft.UI.Xaml.Automation.Peers.PatternInterface.ExpandCollapse);
                provider.Expand();
                await Task.Delay(300);
                if (provider.ExpandCollapseState != Microsoft.UI.Xaml.Automation.ExpandCollapseState.Expanded)
                    throw new InvalidOperationException(spec.Id + " did not expand");
            }
            else if (!touch && !string.IsNullOrEmpty(spec.State))
                awaited = await ApplyVisualStateAsync(spec.Id, menu.Items[0], spec.State, false, spec.StoryboardTimeoutMs);
            presenter.UpdateLayout();
            var bitmap = new RenderTargetBitmap();
            int w = (int)Math.Round(presenter.ActualWidth * spec.Scale);
            int h = (int)Math.Round(presenter.ActualHeight * spec.Scale);
            byte[] pixels = [];
            for (int same = 0, tries = 0; same < 3; ++tries)
            {
                if (tries == 40) throw new InvalidOperationException(spec.Id + ": popup did not settle");
                await bitmap.RenderAsync(presenter, w, h);
                var next = (await bitmap.GetPixelsAsync()).ToArray();
                same = next.AsSpan().SequenceEqual(pixels) ? same + 1 : 0;
                pixels = next;
                await Task.Delay(40);
            }
            string file = spec.Id + ".bgra";
            File.WriteAllBytes(Path.Combine(folder, file), pixels);
            var layout = Dump.DumpLayout(presenter);
            var automation = Dump.DumpAutomation(presenter, presenter);
            var script = spec.Script is { Count: > 0 } ? await MenuScript(window, anchor, menu, spec, closed.Task, events!) : null;
            return new { id = spec.Id, control = spec.CaseGroup, xaml_control = spec.Control,
                theme = spec.Theme, scale = spec.Scale, flow_direction = spec.FlowDirection,
                logical_width = presenter.ActualWidth, logical_height = presenter.ActualHeight,
                width = bitmap.PixelWidth, height = bitmap.PixelHeight, file, state = spec.State,
                touch_requests = requests, storyboard_awaited = awaited, layout, automation, script_log = script };
        }
        finally
        {
            menu.Hide();
            if (opened.Task.IsCompleted) await closed.Task.WaitAsync(TimeSpan.FromSeconds(5));
            canvas.FlowDirection = previousFlow;
            canvas.Children.Clear();
        }
    }
}

using System;
using System.Collections.Generic;
using System.Text;
using System.Text.Json.Serialization;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Documents;
using Microsoft.UI.Xaml.Media;
using Windows.Foundation;

namespace Reference;

public sealed class SizeDto
{
    public double Width { get; set; }
    public double Height { get; set; }
}

public sealed class TextLineDto
{
    public int Utf16Start { get; set; }
    public int Utf16End { get; set; }
    public int Utf8Start { get; set; }
    public int Utf8End { get; set; }
    public double X { get; set; }
    public double Y { get; set; }
    public double Width { get; set; }
    public double Height { get; set; }
    public string Text { get; set; } = "";
}

public sealed class LayoutNode
{
    public string Type { get; set; } = "";
    public string Name { get; set; } = "";
    public string Visibility { get; set; } = "Visible";
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? FontFamily { get; set; }
    public bool IsText { get; set; }
    public bool IsIcon { get; set; }
    public RectDto Rect { get; set; } = new();
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public SizeDto? DesiredSize { get; set; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public List<TextLineDto>? TextLines { get; set; }
    public List<LayoutNode> Children { get; set; } = new();
}

public sealed class AutomationNode
{
    public string ControlType { get; set; } = "";
    public string Name { get; set; } = "";
    public string AutomationId { get; set; } = "";
    public bool IsEnabled { get; set; }
    public bool HasKeyboardFocus { get; set; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? ToggleState { get; set; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? ExpandState { get; set; }
    public List<string> Patterns { get; set; } = new();
    public RectDto Rect { get; set; } = new();
    public List<AutomationNode> Children { get; set; } = new();
}

public sealed class RectDto
{
    public double X { get; set; }
    public double Y { get; set; }
    public double Width { get; set; }
    public double Height { get; set; }
}

public static class Dump
{
    private static readonly PatternInterface[] KnownPatterns =
    {
        PatternInterface.Invoke,
        PatternInterface.Toggle,
        PatternInterface.Value,
        PatternInterface.RangeValue,
        PatternInterface.Selection,
        PatternInterface.SelectionItem,
        PatternInterface.Scroll,
        PatternInterface.ExpandCollapse,
        PatternInterface.Text,
    };

    public static LayoutNode DumpLayout(FrameworkElement frameRoot, double logicalScale = 1.0, bool includeDesiredSize = false, bool includeTextLines = false)
    {
        return WalkVisual(frameRoot, frameRoot, logicalScale, includeDesiredSize, includeTextLines);
    }

    public static List<TextLineDto> ExtractTextLines(TextBlock tb, double inv)
    {
        var result = new List<TextLineDto>();
        string text = tb.Text ?? "";
        if (text.Length == 0)
        {
            return result;
        }
        // WinUI TextBlock lazily creates its TextBlockView on first ContentStart access;
        // force a layout pass afterwards so TextPointer.GetCharacterRect returns real line boxes.
        _ = tb.ContentStart;
        tb.InvalidateMeasure();
        tb.UpdateLayout();

        // Walk each Run's own ContentStart so multi-Run TextBlocks (Inlines) map character rects accurately.
        var runs = new List<(TextPointer ptr, string txt)>();
        var fullSb = new StringBuilder();
        foreach (var inl in tb.Inlines)
        {
            if (inl is Run r && !string.IsNullOrEmpty(r.Text) && r.ContentStart != null)
            {
                runs.Add((r.ContentStart, r.Text));
                fullSb.Append(r.Text);
            }
        }
        if (runs.Count == 0 && tb.ContentStart != null)
        {
            runs.Add((tb.ContentStart, text));
            fullSb.Append(text);
        }
        if (runs.Count == 0)
        {
            return result;
        }
        text = fullSb.ToString();

        int lineStart = -1;
        double lineTop = 0.0;
        double lineBottom = 0.0;
        double lineLeft = 0.0;
        double lineRight = 0.0;

        void Flush(int endIdx)
        {
            if (lineStart < 0 || endIdx <= lineStart)
            {
                return;
            }
            int u8s = Encoding.UTF8.GetByteCount(text, 0, lineStart);
            int u8e = Encoding.UTF8.GetByteCount(text, 0, endIdx);
            result.Add(new TextLineDto
            {
                Utf16Start = lineStart,
                Utf16End = endIdx,
                Utf8Start = u8s,
                Utf8End = u8e,
                X = Math.Round(lineLeft * inv, 3),
                Y = Math.Round(lineTop * inv, 3),
                Width = Math.Round(Math.Max(0.0, lineRight - lineLeft) * inv, 3),
                Height = Math.Round(Math.Max(0.0, lineBottom - lineTop) * inv, 3),
                Text = text.Substring(lineStart, endIdx - lineStart),
            });
        }

        int globalIdx = 0;
        foreach (var (basePtr, rtxt) in runs)
        {
            int j = 0;
            while (j < rtxt.Length)
            {
                int step = (char.IsHighSurrogate(rtxt[j]) && j + 1 < rtxt.Length && char.IsLowSurrogate(rtxt[j + 1])) ? 2 : 1;
                var pStart = basePtr.GetPositionAtOffset(j, LogicalDirection.Forward);
                var pEnd = basePtr.GetPositionAtOffset(j + step, LogicalDirection.Backward);
                if (pStart == null)
                {
                    j += step;
                    globalIdx += step;
                    continue;
                }
                Rect rStart = pStart.GetCharacterRect(LogicalDirection.Forward);
                Rect rEnd = pEnd != null ? pEnd.GetCharacterRect(LogicalDirection.Backward) : rStart;
                double charLeft = rStart.Left;
                double charRight = Math.Max(rStart.Right, rEnd.Right);
                double charBottom = rStart.Top + rStart.Height;

                if (lineStart < 0)
                {
                    lineStart = globalIdx;
                    lineTop = rStart.Top;
                    lineBottom = charBottom;
                    lineLeft = charLeft;
                    lineRight = charRight;
                }
                else if (rStart.Top >= lineBottom - 0.5 || charBottom <= lineTop + 0.5)
                {
                    Flush(globalIdx);
                    lineStart = globalIdx;
                    lineTop = rStart.Top;
                    lineBottom = charBottom;
                    lineLeft = charLeft;
                    lineRight = charRight;
                }
                else
                {
                    if (!char.IsWhiteSpace(rtxt[j]))
                    {
                        if (charLeft < lineLeft) lineLeft = charLeft;
                        if (charRight > lineRight) lineRight = charRight;
                    }
                    if (rStart.Top < lineTop) lineTop = rStart.Top;
                    if (charBottom > lineBottom) lineBottom = charBottom;
                }
                j += step;
                globalIdx += step;
            }
        }
        Flush(text.Length);
        return result;
    }

    private static LayoutNode WalkVisual(DependencyObject current, FrameworkElement frameRoot, double logicalScale, bool includeDesiredSize, bool includeTextLines)
    {
        var node = new LayoutNode
        {
            Type = current.GetType().Name,
        };

        if (current is FrameworkElement fe)
        {
            node.Name = fe.Name ?? "";
            node.Visibility = fe.Visibility.ToString();
            node.IsText = fe is TextBlock or RichTextBlock;
            if (fe is TextBlock { Name: "KeyboardAcceleratorTextBlock" } shortcut)
                node.FontFamily = shortcut.FontFamily.Source;
            node.IsIcon = fe is FontIcon or SymbolIcon or PathIcon;
            try
            {
                var transform = fe.TransformToVisual(frameRoot);
                var bounds = transform.TransformBounds(new Rect(0, 0, fe.ActualWidth, fe.ActualHeight));
                double inv = logicalScale > 0 ? 1.0 / logicalScale : 1.0;
                node.Rect = new RectDto
                {
                    X = Math.Round(bounds.X * inv, 3),
                    Y = Math.Round(bounds.Y * inv, 3),
                    Width = Math.Round(bounds.Width * inv, 3),
                    Height = Math.Round(bounds.Height * inv, 3),
                };
                if (includeDesiredSize)
                {
                    node.DesiredSize = new SizeDto
                    {
                        Width = Math.Round(fe.DesiredSize.Width * inv, 3),
                        Height = Math.Round(fe.DesiredSize.Height * inv, 3),
                    };
                }
                if (includeTextLines && fe is TextBlock tbLines)
                {
                    node.TextLines = ExtractTextLines(tbLines, inv);
                }
            }
            catch
            {
                node.Rect = new RectDto();
            }
        }

        int count = VisualTreeHelper.GetChildrenCount(current);
        for (int i = 0; i < count; i++)
        {
            var child = VisualTreeHelper.GetChild(current, i);
            node.Children.Add(WalkVisual(child, frameRoot, logicalScale, includeDesiredSize, includeTextLines));
        }

        return node;
    }

    public static AutomationNode DumpAutomation(FrameworkElement frameRoot, FrameworkElement targetRoot, double logicalScale = 1.0, double layoutNormalizeScale = 1.0)
    {
        double hostDpi = frameRoot.XamlRoot?.RasterizationScale ?? 1.0;
        double totalScale = hostDpi * (logicalScale > 0 ? logicalScale : 1.0);
        double inv = totalScale > 0 ? 1.0 / totalScale : 1.0;
        double normInv = layoutNormalizeScale > 0 ? 1.0 / layoutNormalizeScale : 1.0;

        Point frameOrigin = new(0, 0);
        var framePeer = FrameworkElementAutomationPeer.CreatePeerForElement(frameRoot);
        if (framePeer != null)
        {
            var fb = framePeer.GetBoundingRectangle();
            if (!fb.IsEmpty && !double.IsInfinity(fb.X) && !double.IsInfinity(fb.Y))
            {
                frameOrigin = new Point(fb.X, fb.Y);
            }
        }
        else
        {
            var anchor = FindFirstPeerElement(targetRoot);
            if (anchor.HasValue)
            {
                var (anchorEl, anchorPeer) = anchor.Value;
                var tb = anchorPeer.GetBoundingRectangle();
                var rel = anchorEl.TransformToVisual(frameRoot).TransformBounds(new Rect(0, 0, anchorEl.ActualWidth, anchorEl.ActualHeight));
                if (!tb.IsEmpty && !double.IsInfinity(tb.X) && !double.IsInfinity(tb.Y))
                {
                    frameOrigin = new Point(tb.X - rel.X * totalScale, tb.Y - rel.Y * totalScale);
                }
            }
        }

        var peer = FrameworkElementAutomationPeer.CreatePeerForElement(targetRoot);
        if (peer == null)
        {
            var relBounds = targetRoot.TransformToVisual(frameRoot).TransformBounds(new Rect(0, 0, targetRoot.ActualWidth, targetRoot.ActualHeight));
            var synthetic = new AutomationNode
            {
                ControlType = targetRoot.GetType().Name,
                Name = targetRoot.Name ?? "",
                Rect = new RectDto
                {
                    X = Math.Round(relBounds.X * normInv, 3),
                    Y = Math.Round(relBounds.Y * normInv, 3),
                    Width = Math.Round(relBounds.Width * normInv, 3),
                    Height = Math.Round(relBounds.Height * normInv, 3),
                },
                IsEnabled = targetRoot is Control c ? c.IsEnabled : true,
            };
            CollectDescendantPeers(targetRoot, frameOrigin, inv, synthetic.Children);
            return synthetic;
        }

        return WalkPeer(peer, frameOrigin, inv, targetRoot is MenuFlyoutPresenter);
    }

    private static (FrameworkElement Element, AutomationPeer Peer)? FindFirstPeerElement(DependencyObject root)
    {
        if (root is FrameworkElement fe)
        {
            var p = FrameworkElementAutomationPeer.CreatePeerForElement(fe);
            if (p != null)
            {
                return (fe, p);
            }
        }
        int count = VisualTreeHelper.GetChildrenCount(root);
        for (int i = 0; i < count; i++)
        {
            var found = FindFirstPeerElement(VisualTreeHelper.GetChild(root, i));
            if (found.HasValue)
            {
                return found;
            }
        }
        return null;
    }

    private static void CollectDescendantPeers(DependencyObject parent, Point frameOrigin, double invScale, List<AutomationNode> into)
    {
        int count = VisualTreeHelper.GetChildrenCount(parent);
        for (int i = 0; i < count; i++)
        {
            var child = VisualTreeHelper.GetChild(parent, i);
            if (child is FrameworkElement fe)
            {
                var p = FrameworkElementAutomationPeer.CreatePeerForElement(fe);
                if (p != null)
                {
                    into.Add(WalkPeer(p, frameOrigin, invScale));
                    continue;
                }
            }
            CollectDescendantPeers(child, frameOrigin, invScale, into);
        }
    }

    private static AutomationNode WalkPeer(AutomationPeer peer, Point frameOrigin, double invScale, bool menu = false)
    {
        var rect = new RectDto();
        try
        {
            var b = peer.GetBoundingRectangle();
            // UIA returns the all-zero rectangle for a fully clipped element.
            // It has no screen position to translate into frame coordinates.
            if (!b.IsEmpty && (b.X != 0 || b.Y != 0 || b.Width != 0 || b.Height != 0) &&
                !double.IsInfinity(b.X) && !double.IsInfinity(b.Y) && !double.IsInfinity(b.Width) && !double.IsInfinity(b.Height))
            {
                rect = new RectDto
                {
                    X = Math.Round((b.X - frameOrigin.X) * invScale, 3),
                    Y = Math.Round((b.Y - frameOrigin.Y) * invScale, 3),
                    Width = Math.Round(b.Width * invScale, 3),
                    Height = Math.Round(b.Height * invScale, 3),
                };
            }
        }
        catch
        {
            // Keep default zero rect if peer cannot report bounds.
        }

        var patterns = new List<string>();
        foreach (var pat in KnownPatterns)
        {
            try
            {
                if (peer.GetPattern(pat) != null)
                {
                    patterns.Add(pat.ToString());
                }
            }
            catch
            {
                // Ignore unsupported pattern queries.
            }
        }

        var node = new AutomationNode
        {
            ControlType = peer.GetAutomationControlType().ToString(),
            Name = peer.GetName() ?? "",
            AutomationId = peer.GetAutomationId() ?? "",
            IsEnabled = peer.IsEnabled(),
            HasKeyboardFocus = peer.HasKeyboardFocus(),
            Patterns = patterns,
            Rect = rect,
        };

        if (menu)
        {
            if (patterns.Contains("Toggle"))
                node.ToggleState = ((Microsoft.UI.Xaml.Automation.Provider.IToggleProvider)peer.GetPattern(PatternInterface.Toggle)).ToggleState.ToString();
            if (patterns.Contains("ExpandCollapse"))
                node.ExpandState = ((Microsoft.UI.Xaml.Automation.Provider.IExpandCollapseProvider)peer.GetPattern(PatternInterface.ExpandCollapse)).ExpandCollapseState.ToString();
        }
        var children = peer.GetChildren();
        if (children != null)
        {
            foreach (var child in children)
            {
                if (child != null)
                {
                    node.Children.Add(WalkPeer(child, frameOrigin, invScale, menu));
                }
            }
        }

        return node;
    }
}

using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Microsoft.UI.Xaml;
using WinRT.Interop;

namespace Reference;

public partial class App
{
    // CTextBoxBaseAutomationPeer::GetUnwrappedPattern delegates to RichEdit.
    // Its native providers are visible to a UIA client outside the XAML thread.
    [ComImport, Guid("30cbe57d-d9d0-452a-ab13-7ac5ac4825ee"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface ICaptionAutomation
    {
        void _VtblGap1_3();
        ICaptionElement ElementFromHandle(IntPtr hwnd);
        void _VtblGap2_16();
        IntPtr CreatePropertyCondition(int property, [MarshalAs(UnmanagedType.Struct)] object value);
    }

    [ComImport, Guid("d22108aa-8ac5-49a5-837b-37bbb3d7591e"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface ICaptionElement
    {
        void _VtblGap1_2();
        ICaptionElement FindFirst(int scope, IntPtr condition);
        void _VtblGap2_10();
        IntPtr GetCurrentPattern(int pattern);
    }

    private static async Task ReadCaptionProviders(Window window, AutomationNode root)
    {
        var search = root.Children.Find(n => n.AutomationId == "CaptionSearch");
        if (search == null) return;
        var hwnd = WindowNative.GetWindowHandle(window);
        await Task.Run(() =>
        {
            var type = Type.GetTypeFromCLSID(new Guid("ff48dba4-60ef-4201-aa87-54103eef594e"), true)!;
            var client = (ICaptionAutomation)Activator.CreateInstance(type)!;
            var owner = client.ElementFromHandle(hwnd);
            var condition = client.CreatePropertyCondition(30011, search.AutomationId);
            try
            {
                var edit = owner.FindFirst(4, condition) ?? throw new InvalidOperationException("CaptionSearch missing from UIA");
                foreach (var (pattern, name) in new[] { (10002, "Value"), (10014, "Text") })
                {
                    var provider = edit.GetCurrentPattern(pattern);
                    if (provider == IntPtr.Zero) continue;
                    Marshal.Release(provider);
                    if (!search.Patterns.Contains(name)) search.Patterns.Add(name);
                }
            }
            finally
            {
                Marshal.Release(condition);
            }
        });
    }
}

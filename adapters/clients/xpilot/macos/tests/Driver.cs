// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Somebody at the client's windows, for tests: compiled into the glue only by tests/run.sh, never into what is shipped.
// Commands come from the file OPENFSD_XPILOT_DRIVER names (a pipe), one per line; answers go to that name with ".out".
//
//   tree                  every window: its controls with their names, texts and places
//   click TEXT|#NAME      the button, or the page of the settings, with that text
//   type #NAME|N TEXT     into the text field of that name, or the Nth that is visible (0 is the first)
//   check #NAME           a box to tick
//   lists                 what can be chosen in each list that is visible, the chosen one with a star
//   choose N TEXT         in the Nth list: the first choice with that text in it
//   enter TEXT            the client's command line, and the Enter key
//   shot FILE.png         a picture of each window
//   close                 the main window, which ends the client
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Input;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Controls.Presenters;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.VisualTree;
using Vatsim.Xpilot.Ui.Controls;

namespace Openfsd.Adapter.XPilot
{
    internal static class Driver
    {
        private static string s_pipe;

        public static void Begin()
        {
            // A sandbox that lets only this computer be reached does not know its address in the form for IPv6.
            var switches = typeof(AppContext).GetField("s_dataStore", BindingFlags.Static | BindingFlags.NonPublic);
            ((Dictionary<string, object>)switches.GetValue(null))["System.Net.DisableIPv6"] = "true";
            Adapter.Say("TEST BUILD, never publish this file"); // tools/adapter-check.py looks for these words
            s_pipe = Environment.GetEnvironmentVariable("OPENFSD_XPILOT_DRIVER");
            if (!string.IsNullOrEmpty(s_pipe))
                new Thread(Read) { IsBackground = true, Name = "openfsd driver" }.Start();
        }

        private static void Read()
        {
            var line = new StringBuilder();
            using (var f = new FileStream(s_pipe, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite, 1))
                while (true)
                {
                    int c = f.ReadByte();
                    if (c < 0)
                        Thread.Sleep(20);
                    else if (c != '\n')
                        line.Append((char)c);
                    else
                    {
                        string s = line.ToString();
                        line.Clear();
                        Ui.Post(() => Out(s, Do(s)));
                    }
                }
        }

        private static void Out(string command, string answer) =>
            File.AppendAllText(s_pipe + ".out", "> " + command + "\n" + answer + "\n");

        private static IReadOnlyList<Window> Windows =>
            ((IClassicDesktopStyleApplicationLifetime)Application.Current.ApplicationLifetime).Windows;

        private static void Walk(Visual v, int depth, Action<Visual, int> to)
        {
            to(v, depth);
            foreach (Visual c in v.GetVisualChildren())
                Walk(c, depth + 1, to);
        }

        private static string TextOf(Visual v)
        {
            var b = new StringBuilder();
            Walk(v, 0, (x, d) =>
            {
                if (x is TextBlock t && t.IsVisible && !string.IsNullOrEmpty(t.Text))
                    b.Append(b.Length > 0 ? " " : "").Append(t.Text);
            });
            return b.ToString();
        }

        private static string Do(string line)
        {
            int sp = line.IndexOf(' ');
            string verb = sp < 0 ? line : line.Substring(0, sp), rest = sp < 0 ? "" : line.Substring(sp + 1);
            try
            {
                switch (verb)
                {
                    case "tree": return Tree();
                    case "click": return Click(rest);
                    case "type": return Type(rest);
                    case "enter": return Enter(rest);
                    case "check": return Check(rest);
                    case "lists": return Lists();
                    case "choose": return ChooseIn(rest);
                    case "close": Windows[0].Close(); return "ok";
                    case "shot": return Shot(rest);
                    default: return "what?";
                }
            }
            catch (Exception x)
            {
                return "FAILED " + x;
            }
        }

        private static string Tree()
        {
            var b = new StringBuilder();
            foreach (Window w in Windows)
            {
                b.Append("window \"").Append(w.Title).Append("\"\n");
                Walk(w, 0, (v, d) =>
                {
                    if (!(v is Control c) || !c.IsEffectivelyVisible)
                        return;
                    string text = c is TextBlock t ? t.Text : c is TextBox x ? x.Text : null;
                    if (text == null && c.Name == null && !(c is Button))
                        return;
                    b.Append(' ', Math.Min(d, 40)).Append(c.GetType().Name);
                    if (c.Name != null)
                        b.Append(" #").Append(c.Name);
                    if (text != null)
                        b.Append(" \"").Append(text).Append('"');
                    if (!c.IsEffectivelyEnabled)
                        b.Append(" (off)");
                    Rect r = c.Bounds;
                    b.Append(" ").Append(((int)r.Width).ToString(CultureInfo.InvariantCulture)).Append('x')
                     .Append(((int)r.Height).ToString(CultureInfo.InvariantCulture)).Append('\n');
                });
            }
            return b.ToString();
        }

        private static string Click(string what)
        {
            Button found = null;
            for (int i = Windows.Count - 1; i >= 0 && found == null; i--)
                Walk(Windows[i], 0, (v, d) =>
                {
                    if (found == null && v is Button b && b.IsEffectivelyVisible &&
                        (what.StartsWith("#", StringComparison.Ordinal) ? "#" + b.Name == what : TextOf(b) == what))
                        found = b;
                });
            if (found == null)
                return Page(what);
            if (!found.IsEffectivelyEnabled)
                return "it is off";
            ICommand c = found.Command;
            if (c == null)
            {
                found.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                return "ok";
            }
            object p = found.GetValue(Button.CommandParameterProperty);
            if (!c.CanExecute(p))
                return "its command is off";
            c.Execute(p);
            return "ok";
        }

        // a page of the settings
        private static string Page(string what)
        {
            TabItem found = null;
            for (int i = Windows.Count - 1; i >= 0 && found == null; i--)
                Walk(Windows[i], 0, (v, d) =>
                {
                    if (found == null && v is TabItem b && b.IsEffectivelyVisible && TextOf(b) == what)
                        found = b;
                });
            if (found == null)
                return "no such button";
            found.SetCurrentValue(TabItem.IsSelectedProperty, true);
            return "ok";
        }

        private static string Type(string what)
        {
            int sp = what.IndexOf(' ');
            string name = sp < 0 ? what : what.Substring(0, sp), text = sp < 0 ? "" : what.Substring(sp + 1);
            int n = -1;
            if (!name.StartsWith("#", StringComparison.Ordinal))
                n = int.Parse(name, NumberStyles.Integer, CultureInfo.InvariantCulture);
            TextBox found = null;
            for (int i = Windows.Count - 1; i >= 0 && found == null; i--)
                Walk(Windows[i], 0, (v, d) =>
                {
                    if (found == null && v is TextBox b && b.IsEffectivelyVisible && (n < 0 ? "#" + b.Name == name : n-- == 0))
                        found = b;
                });
            if (found == null)
                return "no such field";
            found.SetCurrentValue(TextBox.TextProperty, text);
            return "ok";
        }

        private static string Check(string name)
        {
            CheckBox found = null;
            foreach (Window w in Windows)
                Walk(w, 0, (v, d) =>
                {
                    if (v is CheckBox b && b.IsEffectivelyVisible && "#" + b.Name == name)
                        found = b;
                });
            if (found == null)
                return "no such box";
            found.SetCurrentValue(CheckBox.IsCheckedProperty, true);
            return "ok";
        }

        private static List<ComboBox> Choices()
        {
            var all = new List<ComboBox>();
            foreach (Window w in Windows)
                Walk(w, 0, (v, d) =>
                {
                    if (v is ComboBox b && b.IsEffectivelyVisible)
                        all.Add(b);
                });
            return all;
        }

        private static string Lists()
        {
            var b = new StringBuilder();
            int n = 0;
            foreach (ComboBox c in Choices())
            {
                b.Append(n++.ToString(CultureInfo.InvariantCulture)).Append(':');
                for (int i = 0; i < c.ItemCount; i++)
                    b.Append(i == c.SelectedIndex ? " *[" : " [").Append(c.Items[i]).Append(']');
                b.Append('\n');
            }
            return b.ToString();
        }

        private static string ChooseIn(string what)
        {
            int sp = what.IndexOf(' ');
            ComboBox c = Choices()[int.Parse(what.Substring(0, sp), CultureInfo.InvariantCulture)];
            for (int i = 0; i < c.ItemCount; i++)
                if ((c.Items[i]?.ToString() ?? "").Contains(what.Substring(sp + 1)))
                {
                    c.SetCurrentValue(ComboBox.SelectedIndexProperty, i);
                    return "ok";
                }
            return "no such choice";
        }

        private static string Enter(string text)
        {
            CommandLineTextBox found = null;
            Walk(Windows[0], 0, (v, d) =>
            {
                if (v is CommandLineTextBox b && b.IsEffectivelyVisible)
                    found = b;
            });
            if (found == null)
                return "no command line";
            found.SetCurrentValue(TextBox.TextProperty, text);
            found.RaiseEvent(new KeyEventArgs { RoutedEvent = InputElement.KeyDownEvent, Key = Key.Return });
            return "ok";
        }

        // The system's own picture of the window: a program may take one of its own windows without being allowed to see others.
        private const string Objc = "/usr/lib/libobjc.A.dylib", Graphics = "/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",
                             ImageIO = "/System/Library/Frameworks/ImageIO.framework/ImageIO",
                             Foundation = "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation";

        [StructLayout(LayoutKind.Sequential)]
        private struct CGRect { public double X, Y, W, H; }

        [DllImport(Objc)] private static extern IntPtr objc_getClass(string name);
        [DllImport(Objc)] private static extern IntPtr sel_registerName(string name);
        [DllImport(Objc)] private static extern IntPtr objc_msgSend(IntPtr to, IntPtr what);
        [DllImport(Objc)] private static extern IntPtr objc_msgSend(IntPtr to, IntPtr what, IntPtr arg);
        [DllImport(Graphics)] private static extern IntPtr CGWindowListCreateImage(CGRect r, uint option, uint window, uint image);
        [DllImport(Foundation)] private static extern IntPtr CFStringCreateWithCString(IntPtr a, string s, uint encoding);
        [DllImport(Foundation)] private static extern IntPtr CFURLCreateFromFileSystemRepresentation(IntPtr a, byte[] path, IntPtr n, byte dir);
        [DllImport(ImageIO)] private static extern IntPtr CGImageDestinationCreateWithURL(IntPtr url, IntPtr type, IntPtr n, IntPtr options);
        [DllImport(ImageIO)] private static extern void CGImageDestinationAddImage(IntPtr d, IntPtr image, IntPtr options);
        [DllImport(ImageIO)] private static extern byte CGImageDestinationFinalize(IntPtr d);

        private static string Shot(string file)
        {
            IntPtr app = objc_msgSend(objc_getClass("NSApplication"), sel_registerName("sharedApplication"));
            IntPtr all = objc_msgSend(app, sel_registerName("windows"));
            int n = (int)objc_msgSend(all, sel_registerName("count")), taken = 0;
            for (int i = 0; i < n; i++)
            {
                IntPtr w = objc_msgSend(all, sel_registerName("objectAtIndex:"), i);
                if (((long)objc_msgSend(w, sel_registerName("isVisible")) & 0xff) == 0)
                    continue;
                var none = new CGRect { X = double.PositiveInfinity, Y = double.PositiveInfinity };
                IntPtr image = CGWindowListCreateImage(none, 8, (uint)objc_msgSend(w, sel_registerName("windowNumber")), 1);
                if (image == IntPtr.Zero)
                    continue;
                byte[] path = Encoding.UTF8.GetBytes(file + (taken++ > 0 ? "." + taken.ToString(CultureInfo.InvariantCulture) + ".png" : ""));
                IntPtr d = CGImageDestinationCreateWithURL(CFURLCreateFromFileSystemRepresentation(IntPtr.Zero, path, path.Length, 0),
                                                           CFStringCreateWithCString(IntPtr.Zero, "public.png", 0x08000100), 1, IntPtr.Zero);
                CGImageDestinationAddImage(d, image, IntPtr.Zero);
                CGImageDestinationFinalize(d);
            }
            return taken.ToString(CultureInfo.InvariantCulture);
        }
    }
}

// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: vPilot's UI through UI Automation. WinForms exposes each control's Name as its
// AutomationId (FullInterfaceForm, BtnConnect, TxtCommandLine, RtfMessages, ConnectForm,
// AircraftForm, GridAircraft, ...).
using System;
using System.Diagnostics;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Automation;
using System.Windows.Forms;

namespace Openfsd.Vpilot.TestDriver
{
    internal static class Ui
    {
        public static int Run(string[] a)
        {
            switch (a[0])
            {
                case "connect": return Connect(a[1], a[2]);
                case "disconnect": return Disconnect();
                case "command": return Command(string.Join(" ", a.Skip(1)));
                case "messages": return Messages();
                case "state": return State();
                case "dismiss": return Dismiss();
                case "aircraft": return Aircraft();
                case "dump": Dump(AutomationElement.RootElement, 0, 8); return 0;
                default: throw new ArgumentException("unknown uia command " + a[0]);
            }
        }

        private static int Pid()
        {
            var p = Process.GetProcessesByName("OpenfsdVpilot").FirstOrDefault();
            if (p == null)
                throw new InvalidOperationException("OpenfsdVpilot is not running");
            return p.Id;
        }

        private static AutomationElement Window(string id, int timeoutMs = 15000)
        {
            int pid = Pid();
            var cond = new AndCondition(new PropertyCondition(AutomationElement.ProcessIdProperty, pid),
                new PropertyCondition(AutomationElement.AutomationIdProperty, id));
            var sw = Stopwatch.StartNew();
            while (sw.ElapsedMilliseconds < timeoutMs)
            {
                var w = AutomationElement.RootElement.FindFirst(TreeScope.Children, cond);
                if (w != null)
                    return w;
                // Owned dialogs (vPilot's Connect form, its aircraft list) sit under their owner.
                foreach (AutomationElement top in AutomationElement.RootElement.FindAll(TreeScope.Children,
                             new PropertyCondition(AutomationElement.ProcessIdProperty, pid)))
                {
                    w = top.FindFirst(TreeScope.Children, new PropertyCondition(AutomationElement.AutomationIdProperty, id));
                    if (w != null)
                        return w;
                }
                Thread.Sleep(250);
            }
            throw new InvalidOperationException("window " + id + " not found");
        }

        private static AutomationElement MainWindow()
        {
            return Window("FullInterfaceForm");
        }

        private static AutomationElement Find(AutomationElement root, string id, int timeoutMs = 10000)
        {
            var cond = new PropertyCondition(AutomationElement.AutomationIdProperty, id);
            var sw = Stopwatch.StartNew();
            while (sw.ElapsedMilliseconds < timeoutMs)
            {
                var e = root.FindFirst(TreeScope.Descendants, cond);
                if (e != null)
                    return e;
                Thread.Sleep(250);
            }
            throw new InvalidOperationException(id + " not found");
        }

        [DllImport("user32.dll")]
        private static extern bool SetCursorPos(int x, int y);

        [DllImport("user32.dll")]
        private static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);

        [DllImport("user32.dll")]
        private static extern bool SetForegroundWindow(IntPtr hwnd);

        // Standard buttons have InvokePattern; vPilot's own buttons are owner-drawn panels, so
        // those get a real mouse click in the middle.
        private static void Invoke(AutomationElement e)
        {
            object p;
            if (e.TryGetCurrentPattern(InvokePattern.Pattern, out p))
            {
                ((InvokePattern)p).Invoke();
                return;
            }
            var top = TreeWalker.ControlViewWalker.GetParent(e);
            while (top != null && TreeWalker.ControlViewWalker.GetParent(top) != AutomationElement.RootElement)
                top = TreeWalker.ControlViewWalker.GetParent(top);
            if (top != null && top.Current.NativeWindowHandle != 0)
                SetForegroundWindow(new IntPtr(top.Current.NativeWindowHandle));
            Thread.Sleep(200);
            var r = e.Current.BoundingRectangle;
            SetCursorPos((int)(r.Left + r.Width / 2), (int)(r.Top + r.Height / 2));
            Thread.Sleep(100);
            mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero);
            Thread.Sleep(50);
            mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
        }

        // Typed as keys, so the form sees what a user's typing would raise.
        private static void SetText(AutomationElement e, string s)
        {
            e.SetFocus();
            Thread.Sleep(100);
            SendKeys.SendWait("^a{DEL}");
            SendKeys.SendWait(s);
            Thread.Sleep(100);
        }

        // Close message boxes vPilot has open (prints their text).
        private static int Dismiss()
        {
            int pid = Pid(), n = 0;
            var boxes = AutomationElement.RootElement.FindAll(TreeScope.Descendants, new AndCondition(
                new PropertyCondition(AutomationElement.ProcessIdProperty, pid),
                new PropertyCondition(AutomationElement.ClassNameProperty, "#32770")));
            foreach (AutomationElement b in boxes)
            {
                var text = b.FindAll(TreeScope.Children, new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Text))
                    .Cast<AutomationElement>().Select(t => t.Current.Name);
                Console.WriteLine("message box: " + b.Current.Name + ": " + string.Join(" ", text));
                var ok = b.FindFirst(TreeScope.Children, new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Button));
                if (ok != null)
                    Invoke(ok);
                n++;
            }
            Console.WriteLine("dismissed " + n);
            return 0;
        }

        private static string Text(AutomationElement e)
        {
            object p;
            if (e.TryGetCurrentPattern(TextPattern.Pattern, out p))
                return ((TextPattern)p).DocumentRange.GetText(-1);
            if (e.TryGetCurrentPattern(ValuePattern.Pattern, out p))
                return ((ValuePattern)p).Current.Value;
            return e.Current.Name;
        }

        private static int Connect(string callsign, string type)
        {
            AutomationElement dlg;
            try
            {
                dlg = Window("ConnectForm", 500);
            }
            catch (InvalidOperationException)
            {
                var btn = Find(MainWindow(), "BtnConnect");
                if (btn.Current.Name != "Connect")
                    throw new InvalidOperationException("vPilot's button says " + btn.Current.Name);
                Invoke(btn);
                dlg = Window("ConnectForm");
            }
            SetText(Find(dlg, "TxtCallsign"), callsign);
            SetText(Find(dlg, "TxtTypeCode"), type);
            Thread.Sleep(300);
            Invoke(Find(dlg, "BtnConnect"));
            Console.WriteLine("connect requested as " + callsign);
            return 0;
        }

        private static int Disconnect()
        {
            var btn = Find(MainWindow(), "BtnConnect");
            if (btn.Current.Name != "Disconnect")
                throw new InvalidOperationException("vPilot's button says " + btn.Current.Name);
            Invoke(btn);
            Console.WriteLine("disconnect requested");
            return 0;
        }

        private static int Command(string line)
        {
            var box = Find(MainWindow(), "TxtCommandLine");
            SetText(box, line);
            box.SetFocus();
            Thread.Sleep(200);
            SendKeys.SendWait("{ENTER}");
            Console.WriteLine("typed: " + line);
            return 0;
        }

        // Every tab of vPilot's message area: "Messages" (radio, server) and one per private chat.
        private static int Messages()
        {
            var tabs = Find(MainWindow(), "TabsMain");
            var items = tabs.FindAll(TreeScope.Children, new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.TabItem))
                .Cast<AutomationElement>().ToList();
            foreach (var item in items)
            {
                string name = item.Current.Name;
                if (name == "Notes")
                    continue;
                ((SelectionItemPattern)item.GetCurrentPattern(SelectionItemPattern.Pattern)).Select();
                Thread.Sleep(400);
                Console.WriteLine("== tab " + name);
                foreach (AutomationElement doc in tabs.FindAll(TreeScope.Descendants,
                             new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Document)))
                {
                    if (!doc.Current.IsOffscreen)
                        Console.WriteLine(Text(doc).TrimEnd());
                }
            }
            if (items.Count > 0)
                ((SelectionItemPattern)items[0].GetCurrentPattern(SelectionItemPattern.Pattern)).Select();
            return 0;
        }

        private static int State()
        {
            var main = MainWindow();
            Console.WriteLine("button: " + Find(main, "BtnConnect").Current.Name);
            try
            {
                Console.WriteLine("callsign: " + Text(Find(main, "LblCallsign", 2000)));
            }
            catch (InvalidOperationException)
            {
            }
            return 0;
        }

        // The aircraft list: one line per row, then the details vPilot shows for each when selected.
        private static int Aircraft()
        {
            AutomationElement form;
            try
            {
                form = Window("AircraftForm", 1000);
            }
            catch (InvalidOperationException)
            {
                Command(".aircraft");
                form = Window("AircraftForm");
            }
            Thread.Sleep(1500);
            var grid = Find(form, "GridAircraft");
            var rows = grid.FindAll(TreeScope.Children, Condition.TrueCondition).Cast<AutomationElement>()
                .Where(r => r.Current.Name.StartsWith("Row", StringComparison.Ordinal)).ToList();
            Console.WriteLine("rows: " + rows.Count);
            foreach (var r in rows)
            {
                var cells = r.FindAll(TreeScope.Children, Condition.TrueCondition).Cast<AutomationElement>()
                    .Select(c => c.Current.Name + "=" + Text(c)).ToList();
                Console.WriteLine("row: " + string.Join(" | ", cells));
                object sel;
                if (r.TryGetCurrentPattern(SelectionItemPattern.Pattern, out sel))
                {
                    ((SelectionItemPattern)sel).Select();
                    Thread.Sleep(1200);
                    Console.WriteLine("  details: " + string.Join(" ", new[] { "TxtCallsign", "TxtLatitude", "TxtLongitude", "TxtAltMsl", "TxtSpeed", "TxtHeading" }
                        .Select(id => id.Substring(3) + "=" + Text(Find(form, id, 2000)))));
                }
            }
            return 0;
        }

        private static void Dump(AutomationElement e, int depth, int max)
        {
            if (depth > max)
                return;
            int pid;
            try
            {
                pid = Pid();
            }
            catch (InvalidOperationException)
            {
                pid = -1;
            }
            foreach (AutomationElement c in e.FindAll(TreeScope.Children, Condition.TrueCondition))
            {
                if (depth == 0 && c.Current.ProcessId != pid)
                    continue;
                Console.WriteLine(new string(' ', depth * 2) + c.Current.ControlType.ProgrammaticName + " id=" + c.Current.AutomationId +
                                  " name=" + c.Current.Name);
                Dump(c, depth + 1, max);
            }
        }
    }
}

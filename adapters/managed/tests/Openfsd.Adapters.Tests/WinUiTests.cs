// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// WinUi on real windows (Windows only), laid out the way designers write them.
using System;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Windows.Forms;

namespace Openfsd.Adapters.Tests
{
    public static class WinUiTests
    {
        private static T Put<T>(Control box, T c, string name, int x, int y, int w, int h, int tab = 0) where T : Control
        {
            c.Name = name;
            c.SetBounds(x, y, w, h);
            c.TabIndex = tab;
            box.Controls.Add(c);
            return c;
        }

        // Three fields, each under its label, and two buttons.
        private static Form Dialog()
        {
            var f = new Form { Text = "Connect", ClientSize = new Size(300, 200), FormBorderStyle = FormBorderStyle.FixedDialog, AutoScaleMode = AutoScaleMode.None };
            for (int i = 0; i < 3; i++)
            {
                Put(f, new Label { AutoSize = false }, "label" + i, 20, 10 + i * 45, 100, 13, i * 2);
                Put(f, new TextBox(), "text" + i, 20, 26 + i * 45, 160, 20, i * 2 + 1);
            }
            f.AcceptButton = Put(f, new Button { DialogResult = DialogResult.OK }, "ok", 20, 160, 75, 23, 8);
            Put(f, new Button(), "cancel", 100, 160, 75, 23, 9);
            return f;
        }

        public static void FindIsStrict()
        {
            using (var f = Dialog())
            {
                Assert.Equal("text1", WinUi.Find<TextBox>(f, "text1").Name);
                Assert.Throws<HookException>(() => WinUi.Find<TextBox>(f, "text9"));
                Assert.Throws<HookException>(() => WinUi.Find<Button>(f, "text1"));
                Put(f, new TextBox(), "text1", 0, 0, 10, 10);
                Assert.Throws<HookException>(() => WinUi.Find<TextBox>(f, "text1"));
            }
        }

        public static void RowsGoAndTheWindowShrinks()
        {
            using (var f = Dialog())
            {
                WinUi.RemoveRows(WinUi.Find<Label>(f, "label1"), WinUi.Find<TextBox>(f, "text1"));
                Assert.Equal(26, WinUi.Find<TextBox>(f, "text0").Top);
                Assert.Equal(71, WinUi.Find<TextBox>(f, "text2").Top);
                Assert.Equal(115, WinUi.Find<Button>(f, "ok").Top);
                Assert.Equal(new Size(300, 155), f.ClientSize);
                f.Show();
                Assert.True(!WinUi.Find<TextBox>(f, "text1").Visible, "gone");
                // the client's code shows it again
                WinUi.Find<TextBox>(f, "text1").Visible = true;
                WinUi.Find<TextBox>(f, "text1").Enabled = true;
                Assert.True(!WinUi.Find<TextBox>(f, "text1").Visible && !WinUi.Find<TextBox>(f, "text1").Enabled, "still gone");
                Assert.Equal("", WinUi.Find<TextBox>(f, "text1").Text, "and readable");
                f.Hide();
            }
        }

        public static void AnchoredControlsFollow()
        {
            using (var f = Dialog())
            {
                var list = Put(f, new ListBox { IntegralHeight = false }, "list", 190, 100, 100, 50);
                list.Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left;
                var ok = WinUi.Find<Button>(f, "ok");
                ok.Anchor = AnchorStyles.Bottom | AnchorStyles.Left;
                WinUi.RemoveRows(WinUi.Find<Label>(f, "label0"), WinUi.Find<TextBox>(f, "text0"));
                Assert.Equal(new Rectangle(190, 55, 100, 50), list.Bounds, "between top and bottom");
                Assert.Equal(115, ok.Top, "at the bottom");
                Assert.Equal(155, f.ClientSize.Height);
            }
        }

        public static void ButtonsCloseUp()
        {
            using (var f = new Form { ClientSize = new Size(500, 100), AutoScaleMode = AutoScaleMode.None })
            {
                var a = Put(f, new Button(), "a", 6, 6, 75, 23);
                var b = Put(f, new Button(), "b", 87, 6, 75, 23);
                var c = Put(f, new Button(), "c", 168, 6, 75, 23);
                var right = Put(f, new Button { Anchor = AnchorStyles.Top | AnchorStyles.Right }, "right", 400, 6, 75, 23);
                WinUi.RemoveColumns(b);
                Assert.Equal("6 87 400", a.Left + " " + c.Left + " " + right.Left);
                Assert.Equal(new Size(500, 100), f.ClientSize);
            }
        }

        public static void TableRowsCollapse()
        {
            using (var f = new Form { AutoScaleMode = AutoScaleMode.None })
            {
                var t = new TableLayoutPanel { ColumnCount = 1, RowCount = 3, Location = new Point(0, 0), Size = new Size(200, 90) };
                for (int i = 0; i < 3; i++)
                {
                    t.RowStyles.Add(new RowStyle(SizeType.Absolute, 30));
                    t.Controls.Add(new Label { Name = "l" + i, Margin = Padding.Empty }, 0, i);
                }
                f.Controls.Add(t);
                WinUi.RemoveRows(WinUi.Find<Label>(f, "l1"));
                f.Show();
                Assert.Equal(30, WinUi.Find<Label>(f, "l2").Top);
                f.Hide();
            }
        }

        public static void TopLine()
        {
            using (var f = Dialog())
            {
                string text = Text.ManagedAccountLine("R&D Net", "Ann", 7);
                var hidden = Put(f, new ListBox { Visible = false }, "list", 0, 0, 50, 50);
                var l = WinUi.AddTopLine(f, text, "hint");
                Assert.Equal(text, l.Text);
                Assert.True(!l.UseMnemonic, "& is shown");
                Assert.Equal(20, l.Left, "in line with the fields, not with what is hidden");
                Assert.True(l.Font.Equals(f.Font), "the window's font");
                int down = WinUi.Find<Label>(f, "label0").Top - 10;
                Assert.True(down > 0 && l.Bottom <= WinUi.Find<Label>(f, "label0").Top, "the rest moved down");
                Assert.Equal(200 + down, f.ClientSize.Height);
                Assert.Equal(down, hidden.Top);
            }
        }

        public static void Title()
        {
            using (var f = Dialog())
            {
                WinUi.NetworkInTitle(f, "Dublin Net");
                Assert.Equal("Connect - Dublin Net", f.Text);
                f.Text = "Connected";
                Assert.Equal("Connected - Dublin Net", f.Text);
            }
        }

        public static void Focus()
        {
            using (var f = Dialog())
            {
                var t = WinUi.Find<TextBox>(f, "text2");
                t.Text = "VPT123";
                WinUi.FocusFirst(f, t);
                WinUi.Find<Button>(f, "ok").Select();
                f.Show();
                Application.DoEvents();
                Assert.True(f.ActiveControl == t, "the field");
                Assert.Equal("VPT123", t.SelectedText);
                f.Hide();
            }
        }

        public static void FailureIsLogged()
        {
            string file = Path.Combine(Path.GetTempPath(), "openfsd-adapter-test-" + Guid.NewGuid().ToString("N") + ".log");
            try
            {
                var written = new Log(file);
                using (var f = Dialog())
                    Assert.True(!WinUi.Try(written, "the server list", () => WinUi.Find<ComboBox>(f, "servers")), "false");
                Assert.True(written.Flush(), "written");
                string log = File.ReadAllText(file);
                Assert.True(log.Contains("the server list not changed") && log.Contains("servers"), log);
            }
            finally
            {
                File.Delete(file);
            }
        }
    }
}

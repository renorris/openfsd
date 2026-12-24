// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Changes to the client's own WinForms windows, in memory: find a control, take it out and close the
// gap, add a line in the window's own look, put the network's name in the title. The client's code
// keeps its controls: what goes is hidden and disabled, not destroyed, so it can still be read.
//
// A change that cannot be made must not stop the client: put each in Try, which logs and goes on.
// Everything here runs on the window's thread, after its constructor.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Linq;
using System.Windows.Forms;

namespace Openfsd.Adapters
{
    public static class WinUi
    {
        // false when the change could not be made; the log says which and why.
        public static bool Try(Log log, string what, Action change)
        {
            try
            {
                change();
                return true;
            }
            catch (Exception e)
            {
                log.Write("user interface: " + what + " not changed: " + e.GetBaseException().Message);
                return false;
            }
        }

        // The one control of that name and type below root, however deep.
        public static T Find<T>(Control root, string name) where T : Control
        {
            var l = All(root).OfType<T>().Where(c => c.Name == name).ToList();
            if (l.Count != 1)
                throw new HookException(typeof(T).Name + " " + name + ": found " + l.Count + ", expected 1");
            return l[0];
        }

        // Every control below root.
        public static IEnumerable<Control> All(Control root)
        {
            foreach (Control c in root.Controls)
            {
                yield return c;
                foreach (var d in All(c))
                    yield return d;
            }
        }

        // A length given at 96 DPI, in this process's pixels.
        public static int Px(int at96)
        {
            using (var g = Graphics.FromHwnd(IntPtr.Zero))
                return (int)Math.Round(at96 * g.DpiX / 96.0);
        }

        // Out of sight, out of the tab order, not reachable by its shortcut key; and it stays that way
        // when the client's code shows or enables it again.
        public static void Hide(Control c)
        {
            Action off = () =>
            {
                c.TabStop = false;
                if (c.Enabled)
                    c.Enabled = false;
                c.Visible = false;
            };
            off();
            c.VisibleChanged += (o, e) =>
            {
                if (c.Visible)
                    off();
            };
            c.EnabledChanged += (o, e) =>
            {
                if (c.Enabled)
                    off();
            };
        }

        // Take controls (all in the same container) out of a window laid out in rows, and close the
        // rows that are empty then: what is below moves up, and a fixed window gets shorter.
        public static void RemoveRows(params Control[] gone)
        {
            var box = Box(gone);
            var stay = Movable(box, gone).Where(c => (c.Anchor & AnchorStyles.Top) != 0 || (c.Anchor & AnchorStyles.Bottom) == 0).ToList();
            int closed;
            var up = UiLayout.CloseRows(stay.Select(c => c.Bounds).ToList(), gone.Select(c => c.Bounds).ToList(), out closed);
            box.SuspendLayout();
            foreach (var c in gone)
                Hide(c);
            if (box is TableLayoutPanel || box is FlowLayoutPanel)
            {
                CloseTableRows(box as TableLayoutPanel, gone);
                box.ResumeLayout(true);
                return;
            }
            for (int i = 0; i < stay.Count; i++)
            {
                if (up[i] == 0)
                    continue;
                bool both = (stay[i].Anchor & AnchorStyles.Bottom) != 0;
                stay[i].SetBounds(0, stay[i].Top - up[i], 0, stay[i].Height + (both ? up[i] : 0),
                    both ? BoundsSpecified.Y | BoundsSpecified.Height : BoundsSpecified.Y);
            }
            box.ResumeLayout(false);
            Grow(box, -closed);
        }

        // Take controls (all in the same container) out of a row, and move what is right of them, in the
        // same row, to the left. What the window keeps at its right edge stays there.
        public static void RemoveColumns(params Control[] gone)
        {
            var box = Box(gone);
            var stay = Movable(box, gone).Where(c => (c.Anchor & AnchorStyles.Left) != 0 && (c.Anchor & AnchorStyles.Right) == 0).ToList();
            var left = UiLayout.CloseColumns(stay.Select(c => c.Bounds).ToList(), gone.Select(c => c.Bounds).ToList());
            box.SuspendLayout();
            foreach (var c in gone)
                Hide(c);
            for (int i = 0; i < stay.Count; i++)
                if (left[i] != 0)
                    stay[i].Left -= left[i];
            box.ResumeLayout(true);
        }

        // A read-only line at the top of a window, in the window's own font and colours; the rest moves
        // down as far as it must.
        public static Label AddTopLine(Form f, string text, string hint)
        {
            var there = f.Controls.Cast<Control>().Where(c => c.Dock == DockStyle.None).ToList();
            var seen = there.Where(Shown).ToList();
            if (seen.Count == 0)
                throw new HookException("the window is empty");
            var l = new Label
            {
                Name = "OpenfsdAccount",
                AutoSize = false,
                AutoEllipsis = true,
                UseMnemonic = false,
                TextAlign = ContentAlignment.MiddleLeft,
                Text = text,
                Font = f.Font,
            };
            int h = TextRenderer.MeasureText("Ag", l.Font).Height;
            int top = seen.Min(c => c.Top), left = seen.Min(c => c.Left), right = seen.Max(c => c.Right);
            int gap = Px(10), down = Math.Max(0, gap + h + gap - top);
            l.SetBounds(left, gap, right - left, h);
            f.SuspendLayout();
            if (down > 0)
            {
                foreach (var c in there)
                    if ((c.Anchor & AnchorStyles.Top) != 0 || (c.Anchor & AnchorStyles.Bottom) == 0)
                        c.Top += down;
            }
            f.Controls.Add(l);
            f.ResumeLayout(false);
            Grow(f, down);
            Hint(f, l, hint);
            return l;
        }

        // A tooltip that lives as long as the window.
        public static void Hint(Form f, Control c, string text)
        {
            var tip = new ToolTip();
            tip.SetToolTip(c, text);
            f.Disposed += (o, e) => tip.Dispose();
        }

        // "<the client's own title> - <network>", also when the client changes its title later.
        public static void NetworkInTitle(Form f, string network)
        {
            string end = " - " + network;
            bool busy = false;
            Action put = () =>
            {
                if (busy || f.Text.EndsWith(end, StringComparison.Ordinal))
                    return;
                busy = true;
                f.Text = f.Text + end;
                busy = false;
            };
            f.TextChanged += (o, e) => put();
            put();
        }

        // The cursor is in this field when the window opens, its text selected so that typing replaces it.
        public static void FocusFirst(Form f, Control c)
        {
            f.Shown += (o, e) =>
            {
                c.Select();
                (c as TextBoxBase)?.SelectAll();
            };
        }

        // ---- helpers ----

        private static Control Box(Control[] gone)
        {
            var box = gone.Select(c => c.Parent).Distinct().ToList();
            if (box.Count != 1 || box[0] == null)
                throw new HookException("the controls are not in one container");
            return box[0];
        }

        private static List<Control> Movable(Control box, Control[] gone)
        {
            return box.Controls.Cast<Control>().Where(c => c.Dock == DockStyle.None && !gone.Contains(c)).ToList();
        }

        // What the control is set to, whether or not its window is open yet (Visible is false until then).
        private static bool Shown(Control c)
        {
            var state = typeof(Control).GetMethod("GetState", System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic,
                null, new[] { typeof(int) }, null);
            return state == null || (bool)state.Invoke(c, new object[] { 2 }); // STATE_VISIBLE
        }

        private static void CloseTableRows(TableLayoutPanel t, Control[] gone)
        {
            if (t == null)
                return;
            foreach (int row in gone.Select(c => t.GetRow(c)).Distinct().Where(r => r >= 0 && r < t.RowStyles.Count))
                if (!t.Controls.Cast<Control>().Any(c => t.GetRow(c) == row && !gone.Contains(c)))
                {
                    t.RowStyles[row].SizeType = SizeType.Absolute;
                    t.RowStyles[row].Height = 0;
                }
        }

        private static void Grow(Control box, int by)
        {
            if (by == 0 || box.Dock != DockStyle.None && !(box is Form))
                return;
            var f = box as Form;
            if (f == null)
            {
                if (!box.AutoSize)
                    box.Height += by;
                return;
            }
            var min = f.MinimumSize;
            if (min.Height > 0)
                f.MinimumSize = new Size(min.Width, Math.Max(0, min.Height + by));
            f.ClientSize = new Size(f.ClientSize.Width, f.ClientSize.Height + by);
        }
    }
}

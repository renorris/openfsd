// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Which profile vatSys loads. The one used last, or the only one there is, is taken without asking. When
// the client asks, its window says what a profile is and where it looks for them.
using System;
using System.Configuration;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Windows.Forms;
using Openfsd.Adapters;

namespace Openfsd.Vatsys
{
    internal static class Profiles
    {
        private const string What = "vatSys needs a profile: the maps, positions and frequencies of the area you control. " +
            "Choose one (grey ones are downloaded), or press Browse. vatSys looks for them in Documents\\vatSys Files\\Profiles.";

        private static AdapterHost host;

        public static void Install(AdapterHost h)
        {
            host = h;
            h.Pass(Targets.Method("vatsys.Program::ChooseProfile()"), typeof(Profiles), prefix: "Choose");
            WinUi.Try(h.Log, "profile window", () =>
                h.Pass(Targets.Constructor("vatsys.ProfileSelectWindow::.ctor()"), typeof(Profiles), postfix: "WindowMade"));
        }

        // Before the client looks: a profile that is gone is as none, and the first openfsd start goes on
        // with the profile of the normal vatSys.
        public static void Prepare(Log log, bool firstStart)
        {
            var s = Settings();
            string path = s["DatasetPath"] as string;
            if (!string.IsNullOrEmpty(path) && !Is(path))
            {
                log.Write("the profile used last is gone: " + path);
                s["DatasetPath"] = "";
            }
            else if (firstStart && !string.IsNullOrEmpty(path))
                s["LoadLastDataset"] = true;
        }

        private static ApplicationSettingsBase Settings()
        {
            return (ApplicationSettingsBase)Targets.Type("vatsys.Properties.Settings").GetProperty("Default", Il.All).GetValue(null, null);
        }

        private static bool Is(string dir)
        {
            return File.Exists(Path.Combine(dir, "Profile.xml")) || File.Exists(Path.Combine(dir, "EmptyProfile.xml"));
        }

        // The client asks when there is no last profile, after "change profile", after one that failed to
        // load and when Shift is held. Only in the first case nobody wants the question.
        private static bool Choose(ref DialogResult __result)
        {
            var s = Settings();
            if ((Control.ModifierKeys & Keys.Shift) != 0 || !string.IsNullOrEmpty(s["DatasetPath"] as string))
                return true;
            string all = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Personal), "vatSys Files", "Profiles");
            var there = Directory.Exists(all) ? Directory.GetDirectories(all).Where(Is).ToArray() : new string[0];
            if (there.Length != 1)
                return true;
            host.Log.Write("the only profile: " + there[0]);
            s["DatasetPath"] = there[0];
            __result = DialogResult.OK;
            return false;
        }

        private static void WindowMade(Form __instance)
        {
            var f = __instance;
            WinUi.Try(host.Log, "profile window", () =>
            {
                var list = (Control)Targets.Field("vatsys.ProfileSelectWindow::listView1").GetValue(f);
                var load = (Control)Targets.Field("vatsys.ProfileSelectWindow::button1").GetValue(f);
                var browse = (Control)Targets.Field("vatsys.ProfileSelectWindow::browseButton").GetValue(f);
                f.SuspendLayout();
                int wider = list.Width / 2, width = list.Width + wider, gap = f.ClientSize.Height - load.Bottom;
                var text = new Label { Text = What, Font = f.Font, AutoSize = false, Location = list.Location, UseMnemonic = false };
                text.Size = new Size(width, TextRenderer.MeasureText(What, f.Font, new Size(width, 0), TextFormatFlags.WordBreak).Height + gap);
                foreach (var c in new[] { list, load, browse })
                    c.Anchor = AnchorStyles.Top | AnchorStyles.Left;
                f.ClientSize = new Size(f.ClientSize.Width + wider, f.ClientSize.Height + text.Height);
                list.SetBounds(list.Left, list.Top + text.Height, width, list.Height);
                load.Top += text.Height;
                browse.Location = new Point(list.Right - browse.Width, browse.Top + text.Height);
                f.Controls.Add(text);
                f.ResumeLayout(true);
            });
        }
    }
}

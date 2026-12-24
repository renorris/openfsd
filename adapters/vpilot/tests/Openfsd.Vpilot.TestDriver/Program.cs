// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: the end-to-end test driver.
//
//   driver uia connect CALLSIGN TYPECODE     open vPilot's connect dialog, fill it, connect
//   driver uia disconnect                    press vPilot's Disconnect
//   driver uia command TEXT...               type a line into vPilot's command line and press Enter
//   driver uia messages                      print vPilot's message pane
//   driver uia aircraft                      open vPilot's aircraft list and print its rows
//   driver uia state                         print vPilot's connect button text and callsign label
//   driver uia dump                          print the UI Automation tree of vPilot's windows
//   driver shot FILE.png                     screenshot of the primary screen
//   driver fsd PORT SCRIPT LOG               a scripted FSD client against `openfsd link` on 127.0.0.1:PORT
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Linq;
using System.Windows.Forms;

namespace Openfsd.Vpilot.TestDriver
{
    internal static class Program
    {
        [STAThread]
        private static int Main(string[] args)
        {
            try
            {
                if (args.Length >= 2 && args[0] == "uia")
                    return Ui.Run(args.Skip(1).ToArray());
                if (args.Length == 2 && args[0] == "shot")
                    return Shot(args[1]);
                if (args.Length == 4 && args[0] == "fsd")
                    return new FsdProbe(int.Parse(args[1]), args[2], args[3]).Run();
                Console.Error.WriteLine("usage: see Program.cs");
                return 2;
            }
            catch (Exception e)
            {
                Console.Error.WriteLine("error: " + e.Message);
                return 1;
            }
        }

        private static int Shot(string path)
        {
            var b = Screen.PrimaryScreen.Bounds;
            using (var bmp = new Bitmap(b.Width, b.Height))
            using (var g = Graphics.FromImage(bmp))
            {
                g.CopyFromScreen(b.Location, Point.Empty, b.Size);
                bmp.Save(path, ImageFormat.Png);
            }
            Console.WriteLine("saved " + path);
            return 0;
        }
    }
}

// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// adapter.log in the state directory: one line per event, from any thread. Never a password.
using System;
using System.IO;

namespace Openfsd.Adapters
{
    public sealed class Log
    {
        private const long KeepBytes = 4 * 1024 * 1024;
        private readonly string path;
        private readonly object mu = new object();

        public Log(string path)
        {
            this.path = path;
            try
            {
                var f = new FileInfo(path);
                if (f.Exists && f.Length > KeepBytes)
                {
                    File.Delete(path + ".1");
                    File.Move(path, path + ".1");
                }
            }
            catch (IOException)
            {
            }
        }

        public void Write(string line)
        {
            lock (mu)
            {
                try
                {
                    File.AppendAllText(path, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff ") + line + Environment.NewLine);
                }
                catch (IOException)
                {
                }
                catch (UnauthorizedAccessException)
                {
                }
            }
        }

        public void Library(int level, string line)
        {
            Write("openfsd " + (level <= 0 ? "debug" : level == 1 ? "info" : level == 2 ? "warn" : "error") + ": " + line);
        }
    }
}

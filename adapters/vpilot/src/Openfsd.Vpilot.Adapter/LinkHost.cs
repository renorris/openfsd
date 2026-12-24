// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// liblink inside vPilot's process. One olink for the life of the process; each time vPilot
// "connects", the adapter attaches it as liblink's in-process FSD client (olink_client_open) and
// hands its lines over (olink_client_write); liblink's lines for the client come back through
// to_client and are fed into vPilot's own receive path. No socket carries FSD.
using System;
using System.Collections.Concurrent;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace Openfsd.Vpilot.Adapter
{
    internal sealed class LinkHost : IDisposable
    {
        private IntPtr k;
        private readonly Native.ToClientFn toClient;
        private readonly Native.ClientClosedFn clientClosed;
        private readonly Native.LogFn log;
        private readonly BlockingCollection<Action> inbox = new BlockingCollection<Action>();
        private readonly Thread dispatcher;
        private readonly Log logFile;

        // Set while vPilot's session object is attached; read on the dispatcher thread.
        private volatile object session;
        private int generation;
        private Decoder decoder;

        // What to do with text for the attached session, and when the link ends it.
        public Action<object, string> Deliver;
        public Action<object, string> Closed;

        public LinkHost(AdapterOptions o, Log logFile)
        {
            this.logFile = logFile;
            toClient = OnToClient;
            clientClosed = OnClientClosed;
            log = OnLog;

            var cfg = new Native.Config();
            Native.olink_config_init(ref cfg);
            var strings = new[]
            {
                cfg.join_link = Native.Utf8(o.JoinLink),
                cfg.state_dir = Native.Utf8(o.StateDir),
                cfg.device_name = Native.Utf8(o.DeviceName ?? "vPilot (openfsd adapter)"),
                cfg.resume_file = Native.Utf8(o.ResumeFile),
                cfg.login_name = Native.Utf8(o.LoginName),
                cfg.p2p_group = Native.Utf8(o.P2PGroup),
            };
            cfg.login_password = Native.Utf8(o.LoginPassword ?? "");
            cfg.login_cid = o.LoginCid;
            try
            {
                cfg.p2p = o.P2P;
                cfg.hold_s = o.HoldSeconds;
                cfg.log_level = o.LogLevel;
                cfg.to_client = Marshal.GetFunctionPointerForDelegate(toClient);
                cfg.client_closed = Marshal.GetFunctionPointerForDelegate(clientClosed);
                cfg.log = Marshal.GetFunctionPointerForDelegate(log);
                var err = new byte[512];
                k = Native.olink_new(ref cfg, err, (UIntPtr)err.Length);
                if (k == IntPtr.Zero)
                    throw new InvalidOperationException("liblink: " + Encoding.UTF8.GetString(err).TrimEnd('\0'));
            }
            finally
            {
                foreach (var p in strings)
                    if (p != IntPtr.Zero)
                        Marshal.FreeHGlobal(p);
                Native.FreeSecret(cfg.login_password); // liblink keeps its own copy
                o.LoginPassword = null;
            }
            if (Native.olink_start(k) != 0)
                throw new InvalidOperationException("liblink: could not start its thread");
            dispatcher = new Thread(Dispatch) { IsBackground = true, Name = "openfsd adapter inbox" };
            dispatcher.Start();
            logFile.Write("liblink " + Native.FromUtf8(Native.olink_version()) + " started");
        }

        public bool Attached
        {
            get { return session != null; }
        }

        // vPilot connects: attach it as liblink's client. liblink answers with $DI.
        public bool Open(object s)
        {
            lock (this)
            {
                if (session != null)
                    Native.olink_client_close(k);
                generation++;
                decoder = Encoding.Default.GetDecoder();
                if (Native.olink_client_open(k) != 0)
                {
                    session = null;
                    return false;
                }
                session = s;
                return true;
            }
        }

        public void Write(string line)
        {
            // vPilot encodes its socket bytes with Encoding.Default; so does this.
            byte[] b = Encoding.Default.GetBytes(line);
            if (session != null)
                Native.olink_client_write(k, b, (UIntPtr)b.Length);
        }

        // vPilot disconnects (after #DP when it logs off; without, liblink holds the session).
        public void Close()
        {
            lock (this)
            {
                if (session == null)
                    return;
                session = null;
                generation++;
                Native.olink_client_close(k);
            }
        }

        public AdapterStatus Status()
        {
            var st = new Native.Status { callsign = new byte[16] };
            if (k != IntPtr.Zero)
                Native.olink_get_status(k, ref st);
            int n = Array.IndexOf(st.callsign, (byte)0);
            return new AdapterStatus
            {
                Attached = session != null,
                ClientConnected = st.client_connected != 0,
                Online = st.online != 0,
                Reconnecting = st.reconnecting != 0,
                Callsign = Encoding.ASCII.GetString(st.callsign, 0, n < 0 ? 16 : n),
                LinesIn = st.lines_in,
                LinesOut = st.lines_out,
                PositionsIn = st.positions_in,
                PositionsOut = st.positions_out,
                Aliases = st.aliases,
                Resumes = st.resumes,
            };
        }

        // liblink's thread: copy and queue, never call into vPilot from here.
        private void OnToClient(IntPtr ud, IntPtr data, UIntPtr len)
        {
            var b = new byte[(int)len];
            Marshal.Copy(data, b, 0, b.Length);
            int gen = generation;
            inbox.Add(() =>
            {
                object s = session;
                if (s == null || gen != generation)
                    return;
                var chars = new char[decoder.GetCharCount(b, 0, b.Length)];
                decoder.GetChars(b, 0, b.Length, chars, 0);
                Deliver?.Invoke(s, new string(chars));
            });
        }

        private void OnClientClosed(IntPtr ud, IntPtr reason)
        {
            string why = Native.FromUtf8(reason) ?? "";
            int gen = generation;
            logFile.Write("liblink ended the client connection: " + why);
            inbox.Add(() =>
            {
                object s;
                lock (this)
                {
                    s = session;
                    if (s == null || gen != generation)
                        return;
                    session = null;
                    generation++;
                }
                Closed?.Invoke(s, why);
            });
        }

        private void OnLog(IntPtr ud, int level, IntPtr line)
        {
            logFile.Write("link " + new[] { "debug", "info", "warn", "error" }[Math.Max(0, Math.Min(3, level))] + ": " +
                          Native.FromUtf8(line));
        }

        private void Dispatch()
        {
            foreach (var a in inbox.GetConsumingEnumerable())
            {
                try
                {
                    a();
                }
                catch (Exception e)
                {
                    logFile.Write("adapter: delivering to vPilot failed: " + e);
                }
            }
        }

        public void Dispose()
        {
            if (k != IntPtr.Zero)
            {
                // olink_free stops the thread and logs off.
                Native.olink_free(k);
                k = IntPtr.Zero;
            }
            inbox.CompleteAdding();
        }
    }

    internal sealed class Log
    {
        private readonly string path;
        private readonly object mu = new object();

        public Log(string path)
        {
            this.path = path;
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
            }
        }
    }
}

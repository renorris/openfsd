// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's own windows that ask for an account do not open once the adapter has failed: whoever types
// a password there would give it to another network's client code.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Windows.Forms;

namespace Openfsd.Adapters
{
    public sealed partial class AdapterHost
    {
        // For a method that opens a window in which the user could type or see an account: the client's own
        // connect window, its settings. It opens while the adapter works; once it has failed the user gets
        // the sentence instead. AccountWindow closes one that is open at that moment.
        public void GateWindow(MethodBase opens, bool byUser = true)
        {
            Placing(opens, () => Gates.PlaceWindow(this, opens, byUser));
        }

        private readonly List<Form> accountWindows = new List<Form>();

        // On the window's thread, when it is made.
        public void AccountWindow(Form f)
        {
            f.Load += (o, e) =>
            {
                if (HasFailed)
                    f.Close(); // before it is drawn
            };
            lock (accountWindows)
                accountWindows.Add(f);
            f.Disposed += (o, e) =>
            {
                lock (accountWindows)
                    accountWindows.Remove(f);
            };
        }

        partial void CloseAccountWindows()
        {
            Form[] open;
            lock (accountWindows)
                open = accountWindows.Where(f => f.IsHandleCreated).ToArray();
            foreach (var f in open)
                try
                {
                    f.BeginInvoke((Action)(() =>
                    {
                        if (!f.Visible)
                            return;
                        f.Close();
                        SayStopped();
                    }));
                }
                catch (InvalidOperationException)
                {
                    // it has just closed
                }
        }
    }
}

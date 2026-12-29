// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What the user sees of the network in the client's own windows: its name and the state of the connection in the main
// window, and in the settings the account of openfsd's client where VATSIM's was. Changed in memory, on the main thread.
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Globalization;
using System.Reflection;
using System.Windows.Input;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.LogicalTree;
using Avalonia.Media;
using Openfsd.Adapters;
using Vatsim.Xpilot.Ui.Connect;
using Vatsim.Xpilot.Ui.ControllerList;
using Vatsim.Xpilot.Ui.MessagesArea;
using Vatsim.Xpilot.Ui.RadioPanel;
using Vatsim.Xpilot.Ui.Settings;
using Vatsim.Xpilot.Ui.ViewModels;
using Vatsim.Xpilot.Ui.Views;

namespace Openfsd.Adapter.XPilot
{
    internal static class MainView
    {
        /// <summary>Where the client has everything it makes. It has made the main window before any other.</summary>
        public static object Services { get; private set; }

        private static MainWindowViewModel s_model;
        private static TextBlock s_line;
        private static string s_state = Text.StateOffline, s_voice = "";
        private static bool s_cancel;

        // The button for the connection: while the client connects, it stops that, which the client itself cannot.
        private sealed class Press : ICommand
        {
            private readonly ICommand _theirs;
            public Press(ICommand theirs) { _theirs = theirs; }
            public event EventHandler CanExecuteChanged { add { } remove { } }
            public bool CanExecute(object p) => true;
            public void Execute(object p)
            {
                if (s_cancel)
                    Net.Current?.Cancel();
                else
                    _theirs.Execute(p);
            }
        }

        public static MainWindow Make(object services)
        {
            Services = services;
            SettingsView.Scope(services); // or the client does not start
            s_model = Hooks.Get<MainWindowViewModel>(services);
            var w = new MainWindow(s_model, Hooks.Get<ControllerListView>(services), Hooks.Get<MessagesAreaContent>(services), Hooks.Get<RadioPanel>(services));
            w.Title = "xPilot - " + Adapter.Network;
            Button enter = Dialog(w)?.FindControl<Button>("ConnectButton");
            if (enter == null || !(w.FindControl<Border>("Toolbar")?.Child is Grid bar) || !Adapt(bar))
                throw new InvalidOperationException(Text.LogWindowDiffers);
            enter.Content = Text.WindowConnect; // it names VATSIM
            Draw();
            Voice.ShowAgain();
            Ui.Post(() =>
            {
                if (Settings.Unread)
                    Adapter.Note(MessageType.Info, Text.MessageDefaultSettings);
            });
            return w;
        }

        // Where the user enters a callsign: somewhere in the window.
        private static ConnectDialog Dialog(ILogical of)
        {
            foreach (ILogical c in of.LogicalChildren)
                if ((c as ConnectDialog ?? Dialog(c)) is ConnectDialog found)
                    return found;
            return null;
        }

        // The bar at the top: buttons on both sides, between them the callsign. The line goes below that.
        private static bool Adapt(Grid bar)
        {
            bool connect = false, plan = false;
            TextBlock callsign = null;
            foreach (Control c in new List<Control>(bar.Children))
            {
                if (c is TextBlock t && Grid.GetColumn(t) == 1)
                    callsign = t;
                if (!(c is StackPanel side))
                    continue;
                foreach (Control inside in side.Children)
                {
                    if (!(inside is Button b))
                        continue;
                    if (ReferenceEquals(b.Command, s_model.ConnectToNetworkCommand))
                    {
                        b.SetValue(Button.CommandProperty, new Press(s_model.ConnectToNetworkCommand)); // it has no setter in this client
                        connect = true;
                    }
                    else if (ReferenceEquals(b.Command, s_model.OpenFlightPlanWebsiteCommand))
                    {
                        b.IsVisible = false; // VATSIM's page
                        plan = true;
                    }
                }
            }
            if (!connect || !plan || callsign == null)
                return false;
            s_line = new TextBlock
            {
                FontSize = 11, TextTrimming = TextTrimming.CharacterEllipsis, HorizontalAlignment = HorizontalAlignment.Center,
                Foreground = new SolidColorBrush(Color.FromRgb(0xb0, 0xb8, 0xc0)),
            };
            var both = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(8, 0, 8, 0) };
            bar.Children.Remove(callsign);
            both.Children.Add(callsign);
            both.Children.Add(s_line);
            Grid.SetColumn(both, 1);
            bar.Children.Add(both);
            return true;
        }

        private static void Draw()
        {
            if (s_line == null)
                return;
            s_line.Text = s_voice.Length > 0 ? Text.WindowStateLineVoice(Adapter.Network, s_state, s_voice) : Text.WindowStateLine(Adapter.Network, s_state);
            ToolTip.SetTip(s_line, s_line.Text);
        }

        public static void State(Phase p, string text)
        {
            s_state = text;
            Draw();
            bool cancel = p == Phase.Connecting;
            if (cancel == s_cancel)
                return;
            s_cancel = cancel;
            Ui.Post(() => // after the client has made its own change for it
            {
                if (s_model == null || s_cancel != cancel)
                    return;
                if (!cancel)
                    s_model.IsNetworkConnecting = true; // the change back sets the button's own words
                s_model.IsNetworkConnecting = false;
                if (cancel)
                    s_model.ConnectButtonText = Text.WindowCancel.ToUpperInvariant();
            });
        }

        public static void VoiceState(string text)
        {
            s_voice = text;
            Draw();
        }
    }

    internal static class SettingsView
    {
        // Its class is not for others, and the interface for this is one of the parts of .NET that the client does not have.
        public static MethodInfo Scope(object services) =>
            services.GetType().GetMethod("CreateScope", Type.EmptyTypes) ?? throw new InvalidOperationException(Text.LogWindowDiffers);

        public static SettingsWindow Make()
        {
            // each window has a scope of its own, and with it new models of its pages
            var m = Hooks.Get<SettingsWindowViewModel>(Scope(MainView.Services).Invoke(MainView.Services, null));
            TabViewModel account = null, sound = null;
            foreach (TabViewModel t in m.Tabs)
            {
                if (t.ViewModel is NetworkSettingsViewModel)
                    account = t;
                if (t.ViewModel is AudioSettingsViewModel)
                    sound = t;
            }
            if (account == null || sound == null)
                throw new InvalidOperationException(Text.LogWindowDiffers);
            account.ViewModel = Account();
            var w = new SettingsWindow(m);
            void Look(object sender, PropertyChangedEventArgs e) => Voice.Page(ReferenceEquals(m.SelectedTab, sound));
            m.PropertyChanged += Look;
            w.Closed += (sender, e) =>
            {
                m.PropertyChanged -= Look;
                Voice.Page(false);
            };
            return w;
        }

        private static Control Account()
        {
            var all = new StackPanel { Margin = new Thickness(23, 22, 23, 20), Spacing = 4 };
            var black = new SolidColorBrush(Color.FromRgb(0, 0, 0)); // the page is white; what is not said is for a dark one
            var grey = new SolidColorBrush(Color.FromRgb(0x55, 0x55, 0x55));
            void Row(string label, string value)
            {
                all.Children.Add(new TextBlock { Text = label, FontSize = 12, Foreground = grey });
                all.Children.Add(new TextBlock
                {
                    Text = value, FontSize = 14, Foreground = black, Margin = new Thickness(0, 0, 0, 10), TextWrapping = TextWrapping.Wrap,
                });
            }
            Row(Text.WindowNetwork, Adapter.Network);
            Row(Text.WindowName, Host.Name.Length > 0 ? Host.Name : Text.WindowYourAccount);
            Row(Text.WindowCid, Host.Cid.ToString(CultureInfo.InvariantCulture));
            all.Children.Add(new TextBlock { Text = Text.WindowSettings, FontSize = 12, Foreground = grey, TextWrapping = TextWrapping.Wrap });
            return all;
        }
    }
}

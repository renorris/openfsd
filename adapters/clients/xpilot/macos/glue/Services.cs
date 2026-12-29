// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's services that ask VATSIM for something, or have the user's account there, and what takes their place. What
// is left goes to xPilot's own project server: a short configuration file and the list of aircraft types.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Net.Http;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Openfsd.Adapters;
using Vatsim.Xpilot;
using Vatsim.Xpilot.Config;
using Vatsim.Xpilot.Io;
using Vatsim.Xpilot.Networking;
using Vatsim.Xpilot.Networking.Aip;
using Vatsim.Xpilot.Networking.XplaneAdapter.Types;
using Vatsim.Xpilot.Ui.MessagesArea;
using Vatsim.Xpilot.Updates;
using Vatsim.Xpilot.Weather;

namespace Openfsd.Adapter.XPilot
{
    // The client's folder for its data, ours: the user's own stays as it is. At the first start it gets their settings,
    // without the account, and the list of aircraft types.
    internal static class Settings
    {
        private const string File_ = "XpilotConfig.json";

        /// <summary>The user's file is there and could not be used.</summary>
        public static bool Unread { get; private set; }

        public static string Folder => Path.Combine(Host.StateDir, "client");

        public static void Prepare()
        {
            Directory.CreateDirectory(Folder);
            string theirs = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Library", "Application Support",
                                         "org.vatsim.xpilot");
            string to = Path.Combine(Folder, File_);
            if (!File.Exists(to))
                Unread = Parts.xp_settings_take(Path.Combine(theirs, File_), to) < 0;
            if (Unread)
                Adapter.Say(Text.LogSettingsUnreadable);
            foreach (string name in new[] { "TypeCodes.json", "TypeCodes.serial" })
                if (!File.Exists(Path.Combine(Folder, name)) && File.Exists(Path.Combine(theirs, name)))
                    Adapter.Try(() => new FileInfo(Path.Combine(theirs, name)).CopyTo(Path.Combine(Folder, name), false));
        }
    }

    // The client's settings, with the account of the network where VATSIM's would be. It is never stored: the class
    // below this one writes the file, and does not hear of it.
    internal sealed class Config : XpilotConfig, IXpilotConfig
    {
        private static string Known => Host.Name.Length > 0 ? Host.Name : Text.WindowYourAccount;

        string IXpilotConfig.Name { get => Known; set { } }
        string IXpilotConfig.NameWithAirport => Known;
        string IXpilotConfig.UserId { get => Host.Cid.ToString(CultureInfo.InvariantCulture); set { } }
        string IXpilotConfig.Password => "";
        string IXpilotConfig.PasswordDecrypted { get => ""; set { } }
        string IXpilotConfig.HomeAirport { get => ""; set { } }
        bool IXpilotConfig.IsConfigRequired => false;
    }

    internal sealed class Downloads : IDownloader
    {
        private readonly Downloader _theirs = new Downloader();

        // The host of the configuration file, which a test may have on this computer.
        private static bool Allowed(string url) =>
            Uri.TryCreate(url, UriKind.Absolute, out Uri u) && Uri.TryCreate(Configuration.Url, UriKind.Absolute, out Uri own) &&
            u.Scheme == own.Scheme && u.Host == own.Host && u.Port == own.Port;

        // No "async" anywhere in the glue: what the compiler makes of it needs a part of .NET that the client does not have.
        public Task<string> DownloadStringAsync(string url)
        {
            if (!Allowed(url))
            {
                Adapter.Say(Text.LogDownloadRefused(url));
                return Task.FromResult("");
            }
            return Then(_theirs.DownloadStringAsync(url), t =>
            {
                if (t.IsCompletedSuccessfully)
                    return t.Result;
                Adapter.Say(Text.LogDownloadFailed(url, t.Exception?.InnerException?.Message ?? "")); // the client goes on with what it has
                return "";
            });
        }

        /// <summary>What Task.ContinueWith does, which the client does not have in this form either.</summary>
        public static Task<R> Then<T, R>(Task<T> first, Func<Task<T>, R> next)
        {
            var end = new TaskCompletionSource<R>();
            first.ConfigureAwait(false).GetAwaiter().UnsafeOnCompleted(() =>
            {
                try
                {
                    end.TrySetResult(next(first));
                }
                catch (Exception x)
                {
                    end.TrySetException(x);
                }
            });
            return end.Task;
        }

        public Task DownloadFileAsync(string url, string path, IProgress<int> progress) => throw new NotSupportedException();

        public Task<HttpResponseMessage> PostJsonResponse(string url, string jsonContent, string jwtToken = null,
                                                          CancellationToken? cancellationToken = null) => throw new NotSupportedException();
    }

    internal sealed class Configuration : IAppConfigurationProvider
    {
        private readonly IDownloader _from;

        public Configuration(IDownloader from)
        {
            _from = from;
        }

        /// <summary>The client's own address for it, with its own variable for another one.</summary>
        public static string Url { get; } = Address();

        private static string Address()
        {
            string s = Environment.GetEnvironmentVariable("XPILOT_CONFIGURATION_URL");
            return string.IsNullOrWhiteSpace(s) ? "https://xpilot.app/configuration.json" : s.Trim();
        }

        public string ConfigurationUrl => Url;
        public string VersionUrl => "";
        public string MetarUrl => "";
        public string AircraftTypesUrl { get; private set; } = "";
        public int AircraftTypesSerial { get; private set; }

        public Task Initialize() => Downloads.Then(_from.DownloadStringAsync(Url), t =>
        {
            Adapter.Try(() => Take(t.Result));
            return true;
        });

        private void Take(string text)
        {
            if (text.Length > 0)
            {
                try
                {
                    AppConfiguration c = JsonSerializer.Deserialize(text, SourceGenerationContext.NewDefault.AppConfiguration);
                    if (c != null)
                    {
                        AircraftTypesUrl = c.AircraftTypesUrl ?? "";
                        AircraftTypesSerial = c.AircraftTypesSerial;
                        return;
                    }
                }
                catch (JsonException x)
                {
                    Adapter.Say(Text.LogDownloadFailed(Url, x.Message));
                }
            }
            // without it: the list that is there already counts as the newest
            if (File.Exists(PathProvider.TypeCodesSerialPath) &&
                int.TryParse(File.ReadAllText(PathProvider.TypeCodesSerialPath), NumberStyles.Integer, CultureInfo.InvariantCulture, out int n))
                AircraftTypesSerial = n;
        }
    }

    internal sealed class NoTokens : IAuthTokenManager
    {
        public string AuthToken => null;
        public Task<string> GetAuthToken(CancellationToken cancellationToken = default) => Task.FromResult<string>(null);
    }

    /// <summary>Weather reports come from our network.</summary>
    internal sealed class Weather : IMetarRepository
    {
        public Task<string> RequestMetar(string station)
        {
            Net net = Net.Current;
            return net != null ? net.RequestMetar(station) : Task.FromResult(Text.MessageNoMetarUnnamed);
        }
    }

    internal sealed class NoCommonFrequencies : ICtafHandler
    {
        public Task GetCtafAsync(string airportId)
        {
            Adapter.Note(MessageType.Info, Text.MessageNoCommonFrequency);
            return Task.CompletedTask;
        }
    }

    // The adapter fits one version of the client, so the client does not update itself while openfsd runs it.
    internal sealed class NoVersions : IVersionChecker
    {
        private int _asked;

        public Task<UpdateCheckResult> CheckForUpdatesAsync()
        {
            // The first is at the start. After that only the command for aircraft models asks, and shows what is thrown.
            if (Interlocked.Increment(ref _asked) > 1)
                throw new ApplicationException(Text.MessageModels);
            return Task.FromResult(new UpdateCheckResult(UpdateStatus.NoUpdate, null));
        }
    }

    internal sealed class NoUpdates : IUpdateExecutor
    {
        public Task DownloadAndLaunchAsync(ChannelVersionInfo channelInfo, PluginReloadCapability pluginReload = null) =>
            throw new ApplicationException(Text.MessageModels);
        public Task DownloadAndLaunchCslAsync(ChannelVersionInfo channelInfo) => throw new ApplicationException(Text.MessageModels);
    }
}

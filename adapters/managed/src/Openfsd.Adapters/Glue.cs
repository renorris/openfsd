// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What a client's glue DLL provides. The glue is the only part that knows the client; it is built
// from OPENFSD_ADAPTERS_PRIVATE and named Openfsd.Adapter.<id>.dll, beside the launcher. It has two
// classes, named by one assembly attribute:
//
//   [assembly: ClientAdapter(typeof(MyClientInfo), typeof(MyClientGlue))]
//
//   ClientInfo runs in the launcher, before any of the client's code is loaded: which program, which
//   builds, where it is installed, which arguments it gets.
//   ClientGlue runs in the client's AppDomain, before the client's entry point: it finds the hook
//   targets, installs the hooks, and joins the client's own logic to AdapterHost.Session.
using System;
using System.Collections.Generic;

namespace Openfsd.Adapters
{
    [AttributeUsage(AttributeTargets.Assembly)]
    public sealed class ClientAdapterAttribute : Attribute
    {
        public ClientAdapterAttribute(Type info, Type glue)
        {
            Info = info;
            Glue = glue;
        }

        public Type Info { get; private set; }
        public Type Glue { get; private set; }
    }

    // One build of the client the glue was checked against, by the SHA-256 of its program.
    public struct ClientBuild
    {
        public string Version;
        public string Sha256; // lower-case hex

        public ClientBuild(string version, string sha256)
        {
            Version = version;
            Sha256 = sha256;
        }
    }

    // Describes the client to the launcher. Needs a public parameterless constructor, and must not
    // touch the client's assemblies: they are not loaded here.
    public abstract class ClientInfo
    {
        // The adapter's id: "vpilot", "vatsys". Also the default state directory's name.
        public abstract string Id { get; }

        // What users call the client: "vatSys".
        public abstract string Name { get; }

        // The client's program, a file name in ProgramFolder. Its hash is what Builds lists.
        public abstract string Program { get; }

        public abstract IList<ClientBuild> Builds { get; }

        // The install directory, or null when the client is not installed. --client overrides it.
        public abstract string FindInstall();

        // The folder of the program in the installation `dir`, which is what --client names: `dir` itself, unless the
        // client keeps its program in a folder below. Must take the program's own folder too: users choose either.
        public virtual string ProgramFolder(string dir)
        {
            return dir;
        }

        // The name of the program's assembly, whose entry point is run.
        public virtual string ProgramAssembly
        {
            get { return System.IO.Path.GetFileNameWithoutExtension(Program); }
        }

        // The client's arguments; `given` is what followed "--" on the launcher's command line. Runs
        // after the state directory exists, so it may prepare files there: the client must neither
        // write the user's own settings nor use the account in them. What it keeps in .NET's user
        // settings (user.config) goes to a place of the adapter's own already, empty at first; files of
        // its own have to be pointed to the state directory. Copy what a user would miss from the
        // originals by a fixed list of harmless names, on the first start, reading them only. Throw ArgumentException,
        // with a message for the user, to refuse an option.
        public virtual string[] Arguments(LaunchOptions o, string[] given)
        {
            return given;
        }
    }

    // Joins the client to the network. Needs a public parameterless constructor. One instance lives
    // as long as the client does.
    public abstract class ClientGlue
    {
        // Before the client's entry point, on the thread that will run it. host.Client is loaded, but
        // none of its code has run. Throw HookException when the build is not what was expected: the
        // client is then not started. The UI thread's loop does not run yet: call
        // host.Session.Pump(...) once it does, from a hook on the client's start-up.
        public abstract void Install(AdapterHost host);

        // How often the session sends each aircraft's Position event, in ms. 0, the default, is none:
        // the glue asks Session.PoseNow for what it draws. For a radar: 5000 or less.
        public virtual uint PositionMs
        {
            get { return 0; }
        }

        // The adapter has failed (AdapterHost.Fail) and never comes back: no events come any more. Show the
        // client as offline. On the thread where it happened, and at any time, also before the client has a
        // window: tell it only what fits what it knows, so "disconnected" only if it was told "connected".
        public virtual void Failed()
        {
        }

        // The client's entry point returned or the process is ending; the session is still up and
        // logs off after this.
        public virtual void Stopping()
        {
        }
    }

    // Test modules (--test-module), for a synthetic simulator and the like. Loaded only when
    // OPENFSD_ADAPTER_TEST=1; installed after the glue. The first public class that implements this
    // is used.
    public interface ITestModule
    {
        void Install(AdapterHost host, string argument);
    }

    // The client's code is not what the glue expects.
    [Serializable]
    public sealed class HookException : Exception
    {
        public HookException(string message) : base(message)
        {
        }

        private HookException(System.Runtime.Serialization.SerializationInfo i, System.Runtime.Serialization.StreamingContext c)
            : base(i, c)
        {
        }
    }
}

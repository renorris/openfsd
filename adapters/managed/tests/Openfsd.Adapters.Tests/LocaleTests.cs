// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The class that tools/text.c makes of locale/ for C#: Openfsd.Text is made of ../text here, with the languages en,
// de, ja and en-XA, and Openfsd.Adapters.Text is the real one.
using System;
using System.Linq;
using System.Reflection;
using System.Text.RegularExpressions;
using System.Threading;
using Shared = Openfsd.Adapters.Text;
using Words = Openfsd.Text;

namespace Openfsd.Adapters.Tests
{
    public static class LocaleTests
    {
        private static void In(string tag, Action what)
        {
            int was = Shared.Language;
            Shared.Language = Array.IndexOf(Words.Tags, tag);
            try
            {
                what();
            }
            finally
            {
                Shared.Language = was;
            }
        }

        public static void EnglishAtFirst()
        {
            Assert.Equal(0, Shared.Language);
            Assert.Equal("en", Shared.Tags[0]);
            Assert.Equal("en de ja en-XA", string.Join(" ", Words.Tags));
            Assert.Equal("Ann is at EIDW", Words.At("Ann", "EIDW"));
            Assert.Equal(0, Shared.Find("xx-none"));
            Assert.Equal(0, Shared.Find(null));
            Assert.Equal(0, Shared.Find("EN"));
            Assert.Equal(0, Shared.Find("en-IE"));
            Assert.Equal(0, Shared.Find(""));
        }

        public static void PlaceholdersInAnotherOrder()
        {
            In("de", () =>
            {
                Assert.Equal("In EIDW ist Ann", Words.At("Ann", "EIDW"));
                Assert.Equal("0xbeef, 0007, 2.5 Meilen", Words.Number(2.5, 7, 0xbeef));
                Assert.Equal("{Ann}", Words.FilledBraces("Ann"));
            });
        }

        public static void Numbers()
        {
            Assert.Equal("one file in C:\\", Words.Files(1, 1, "C:\\"));
            Assert.Equal("0 files in C:\\", Words.Files(0, 0, "C:\\"));
            Assert.Equal("2.5 miles, 0007, 0xbeef", Words.Number(2.5, 7, 0xbeef));
            In("de", () =>
            {
                Assert.Equal("C:\\: eine Datei", Words.Files(1, 1, "C:\\"));
                Assert.Equal("C:\\: 5 Dateien", Words.Files(5, 5, "C:\\"));
            });
            In("ja", () => Assert.Equal("C:\\ 1", Words.Files(1, 1, "C:\\"), "one form for all"));
        }

        public static void EnglishWhereATranslationHasNothing()
        {
            In("de", () => Assert.Equal("not translated: x", Words.NotTranslated("x")));
            In("ja", () => Assert.Equal("Ann is at EIDW", Words.At("Ann", "EIDW")));
        }

        public static void TheMadeUpLanguage()
        {
            In("en-XA", () =>
            {
                string s = Words.At("Ann", "EIDW");
                Assert.True(s.StartsWith("[Ann \u00eds \u00e1t EIDW", StringComparison.Ordinal) && s.EndsWith("]", StringComparison.Ordinal), s);
            });
        }

        // A brace or a backslash in a text, or in what is filled in, is only that.
        public static void WhatLooksLikeAFormat()
        {
            Assert.Equal("{as it is} 100%", Words.Braces);
            Assert.Equal("{Ann} \"\\", Words.FilledBraces("Ann"));
            Assert.Equal("{0} is at {place}", Words.At("{0}", "{place}"));
            Assert.Equal(" is at ", Words.At(null, ""));
        }

        public static void TheLogIsInEnglish()
        {
            foreach (string tag in Words.Tags)
                In(tag, () =>
                {
                    Assert.Equal("Ann is at EIDW", Words.LogAt("Ann", "EIDW"), tag);
                    Assert.Equal("1 file, 2 files", Words.LogFiles(1, 1) + ", " + Words.LogFiles(2, 2), tag);
                });
        }

        public static void ForSomebodyElse()
        {
            In("de", () =>
            {
                Assert.Equal("Ann is at EIDW", Shared.InEnglish(() => Words.At("Ann", "EIDW")));
                Assert.Equal("Ann is at EIDW, Ann is at EIDW", Shared.InEnglish(() => Shared.InEnglish(() => Words.At("Ann", "EIDW")) + ", " + Words.At("Ann", "EIDW")), "one in another");
                Assert.Throws<InvalidOperationException>(() => Shared.InEnglish(() => { throw new InvalidOperationException(); }));
                Assert.Equal("In EIDW ist Ann", Words.At("Ann", "EIDW"), "and then the user's again");
                string other = null;
                Shared.InEnglish(() =>
                {
                    var t = new Thread(() => other = Words.At("Ann", "EIDW"));
                    t.Start();
                    t.Join();
                    return "";
                });
                Assert.Equal("In EIDW ist Ann", other, "another thread is not concerned");
            });
        }

        // Every text of the adapters, in every language that this build has.
        public static void EveryTextCanBeMade()
        {
            int n = 0;
            string[] first = null;
            for (int l = 0; l < Shared.Tags.Length; l++)
            {
                Shared.Language = l;
                try
                {
                    var all = typeof(Shared).GetMethods(BindingFlags.Public | BindingFlags.Static | BindingFlags.DeclaredOnly)
                        .Where(m => m.ReturnType == typeof(string) && m.Name != "InEnglish").OrderBy(m => m.Name, StringComparer.Ordinal).ToArray();
                    var said = all.Select(m => (string)m.Invoke(null, m.GetParameters().Select(p => Value(p.ParameterType)).ToArray())).ToArray();
                    first = first ?? said;
                    for (int i = 0; i < all.Length; i++, n++)
                    {
                        Assert.True(said[i].Length > 0 && said[i].IndexOfAny(new[] { '{', '}' }) < 0, all[i].Name + ": " + said[i]);
                        if (Regex.IsMatch(all[i].Name, "Log[A-Z]")) // of a section "log"
                            Assert.Equal(first[i], said[i], all[i].Name + " is a log line");
                        else if (Shared.Tags[l] == "en-XA")
                            Assert.True(said[i] != first[i] && said[i][0] == '[', all[i].Name + ": " + said[i]);
                    }
                }
                finally
                {
                    Shared.Language = 0;
                }
            }
            Assert.True(n >= 300 * Shared.Tags.Length, n + " texts");
        }

        private static object Value(Type t)
        {
            return t == typeof(string) ? "x" : Convert.ChangeType(2, t, System.Globalization.CultureInfo.InvariantCulture);
        }
    }
}

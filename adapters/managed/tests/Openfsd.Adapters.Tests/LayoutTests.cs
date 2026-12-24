// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The binding's structs against abi/layout.tsv, which is what the C compilers make of adapter.h.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Openfsd.Adapters.Tests
{
    public static class LayoutTests
    {
        // struct -> field ("*": the size) -> offset
        private static Dictionary<string, Dictionary<string, int>> Table(int column)
        {
            var r = new Dictionary<string, Dictionary<string, int>>();
            foreach (var w in File.ReadAllLines(Program.LayoutFile).Skip(1).Select(l => l.Split('\t')))
            {
                if (!r.ContainsKey(w[0]))
                    r[w[0]] = new Dictionary<string, int>();
                r[w[0]][w[1]] = int.Parse(w[column]);
            }
            return r;
        }

        private static Type Struct(string name)
        {
            if (name == "oa_pose")
                return typeof(OaPose);
            if (name == "oa_own")
                return typeof(OaOwn);
            var t = typeof(OaNative).GetNestedType(name, BindingFlags.NonPublic);
            Assert.True(t != null, "the binding has " + name);
            return t;
        }

        private static FieldInfo[] Fields(Type t)
        {
            return t.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic).OrderBy(f => f.MetadataToken).ToArray();
        }

        // What this runtime does with them.
        public static void ThisProcess()
        {
            var table = Table(IntPtr.Size == 4 ? 2 : 3);
            Assert.True(table.Count >= 10, "every struct is in the table");
            foreach (var s in table)
            {
                var t = Struct(s.Key);
                Assert.Equal(s.Value["*"], Marshal.SizeOf(t), "sizeof " + s.Key);
                Assert.Equal(s.Value.Count - 1, Fields(t).Length, "fields of " + s.Key);
                foreach (var f in Fields(t))
                    Assert.Equal(s.Value[f.Name], (int)Marshal.OffsetOf(t, f.Name), s.Key + "." + f.Name);
            }
        }

        // The rule both runtimes follow, for x86 and x64 alike, wherever the tests run.
        public static void BothArchitectures()
        {
            foreach (int ptr in new[] { 4, 8 })
                foreach (var s in Table(ptr == 4 ? 2 : 3))
                {
                    int at = 0, max = 1;
                    foreach (var f in Fields(Struct(s.Key)))
                    {
                        int size, align;
                        Measure(f, ptr, out size, out align);
                        at = (at + align - 1) / align * align;
                        Assert.Equal(s.Value[f.Name], at, (ptr * 8) + "-bit " + s.Key + "." + f.Name);
                        at += size;
                        max = Math.Max(max, align);
                    }
                    Assert.Equal(s.Value["*"], (at + max - 1) / max * max, (ptr * 8) + "-bit sizeof " + s.Key);
                }
        }

        private static void Measure(FieldInfo f, int ptr, out int size, out int align)
        {
            var buf = f.GetCustomAttribute<FixedBufferAttribute>();
            Measure(buf != null ? buf.ElementType : f.FieldType, ptr, out size, out align);
            if (buf != null)
                size *= buf.Length;
        }

        private static void Measure(Type t, int ptr, out int size, out int align)
        {
            if (t == typeof(IntPtr))
            {
                size = align = ptr;
                return;
            }
            if (t.IsPrimitive)
            {
                size = align = Marshal.SizeOf(t);
                return;
            }
            int at = 0, max = 1;
            foreach (var f in Fields(t))
            {
                int s, a;
                Measure(f, ptr, out s, out a);
                at = (at + a - 1) / a * a + s;
                max = Math.Max(max, a);
            }
            align = max;
            size = (at + max - 1) / max * max;
        }
    }
}

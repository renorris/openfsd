// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The arithmetic behind WinUi: how the controls that stay move when others go. Pure, so that it is
// tested without a window.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Linq;

namespace Openfsd.Adapters
{
    public static class UiLayout
    {
        // How far up each kept rectangle moves when the removed ones are gone. A row closes only when
        // nothing kept is left in it. `closed` is how much shorter their container can be.
        public static int[] CloseRows(IList<Rectangle> kept, IList<Rectangle> removed, out int closed)
        {
            return Close(kept.Select(r => new Span(r.Top, r.Bottom)).ToList(),
                removed.Select(r => new Span(r.Top, r.Bottom)).ToList(), out closed);
        }

        // How far left each kept rectangle moves: those right of a removed one, in the same row.
        public static int[] CloseColumns(IList<Rectangle> kept, IList<Rectangle> removed)
        {
            var move = new int[kept.Count];
            var rest = removed.ToList();
            while (rest.Count > 0)
            {
                // the removed ones of one row
                var row = new Span(rest[0].Top, rest[0].Bottom);
                var here = rest.Where(r => row.Meets(new Span(r.Top, r.Bottom))).ToList();
                rest.RemoveAll(r => here.Contains(r));
                var idx = Enumerable.Range(0, kept.Count).Where(i => row.Meets(new Span(kept[i].Top, kept[i].Bottom))).ToList();
                int closed;
                var m = Close(idx.Select(i => new Span(kept[i].Left, kept[i].Right)).ToList(),
                    here.Select(r => new Span(r.Left, r.Right)).ToList(), out closed);
                for (int i = 0; i < idx.Count; i++)
                    move[idx[i]] += m[i];
            }
            return move;
        }

        private struct Span
        {
            public readonly int A, B;

            public Span(int a, int b)
            {
                A = a;
                B = b;
            }

            public bool Meets(Span o)
            {
                return A < o.B && o.A < B;
            }
        }

        private static int[] Close(List<Span> kept, List<Span> removed, out int closed)
        {
            var move = new int[kept.Count];
            closed = 0;
            // Join neighbours that nothing kept lies between.
            var bands = new List<Span>();
            foreach (var r in removed.OrderBy(x => x.A))
            {
                if (bands.Count > 0)
                {
                    var both = new Span(bands[bands.Count - 1].A, Math.Max(bands[bands.Count - 1].B, r.B));
                    if (!kept.Any(k => k.Meets(both)))
                    {
                        bands[bands.Count - 1] = both;
                        continue;
                    }
                }
                bands.Add(r);
            }
            foreach (var b in bands)
            {
                if (kept.Any(k => k.Meets(b)))
                    continue;
                var after = kept.Where(k => k.A >= b.B).ToList();
                var before = kept.Where(k => k.B <= b.A).ToList();
                // To the start of what follows; at the end, back to the end of what is before.
                int gap = after.Count > 0 ? after.Min(k => k.A) - b.A : before.Count > 0 ? b.B - before.Max(k => k.B) : b.B - b.A;
                closed += gap;
                for (int i = 0; i < kept.Count; i++)
                    if (kept[i].A >= b.B)
                        move[i] += gap;
            }
            return move;
        }
    }
}

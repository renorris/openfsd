// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Compiled access to members the glue only knows at run time, for what runs many times a second
// (reflection boxes, and is some hundred times slower than a call).
using System;
using System.Linq;
using System.Linq.Expressions;
using System.Reflection;

namespace Openfsd.Adapters
{
    public static class Fast
    {
        // instance => (T)instance.field. For a static field the instance is ignored.
        public static Func<object, T> Get<T>(FieldInfo f)
        {
            var o = Expression.Parameter(typeof(object));
            return Expression.Lambda<Func<object, T>>(
                To(Expression.Field(f.IsStatic ? null : Expression.Convert(o, f.DeclaringType), f), typeof(T)), o).Compile();
        }

        public static Func<object, T> Get<T>(PropertyInfo p)
        {
            return Call<Func<object, T>>(p.GetGetMethod(true));
        }

        // (instance, value) => instance.field = value. Not for the fields of a boxed struct.
        public static Action<object, T> Set<T>(FieldInfo f)
        {
            var o = Expression.Parameter(typeof(object));
            var v = Expression.Parameter(typeof(T));
            return Expression.Lambda<Action<object, T>>(
                Expression.Assign(Expression.Field(f.IsStatic ? null : Expression.Convert(o, f.DeclaringType), f), To(v, f.FieldType)),
                o, v).Compile();
        }

        public static Action<object, T> Set<T>(PropertyInfo p)
        {
            return Call<Action<object, T>>(p.GetSetMethod(true));
        }

        // A delegate for a method: its first parameter is the instance (none for a static method), the
        // others the method's, each converted to and from the delegate's own types (object, enum numbers).
        public static TDelegate Call<TDelegate>(MethodInfo m) where TDelegate : class
        {
            var sig = typeof(TDelegate).GetMethod("Invoke");
            var ps = sig.GetParameters().Select(p => Expression.Parameter(p.ParameterType)).ToArray();
            int skip = m.IsStatic ? 0 : 1;
            var want = m.GetParameters();
            if (ps.Length != want.Length + skip)
                throw new HookException(m.Name + ": takes " + want.Length + " arguments");
            Expression call = Expression.Call(m.IsStatic ? null : Expression.Convert(ps[0], m.DeclaringType), m,
                want.Select((w, i) => To(ps[i + skip], w.ParameterType)));
            if (sig.ReturnType != typeof(void) && sig.ReturnType != call.Type)
                call = To(call, sig.ReturnType);
            return Expression.Lambda<TDelegate>(call, ps).Compile();
        }

        // A constructor as a delegate that returns the new object.
        public static TDelegate New<TDelegate>(ConstructorInfo c) where TDelegate : class
        {
            var sig = typeof(TDelegate).GetMethod("Invoke");
            var ps = sig.GetParameters().Select(p => Expression.Parameter(p.ParameterType)).ToArray();
            var body = Expression.New(c, c.GetParameters().Select((w, i) => To(ps[i], w.ParameterType)));
            return Expression.Lambda<TDelegate>(To(body, sig.ReturnType), ps).Compile();
        }

        private static Expression To(Expression e, Type t)
        {
            return e.Type == t ? e : Expression.Convert(e, t);
        }
    }
}

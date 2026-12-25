// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Declarations to compile the glue against, without code: written by tools/refgen (declare). Never shipped.

.assembly extern mscorlib { .publickeytoken = (B7 7A 5C 56 19 34 E0 89) .ver 4:0:0:0 }
.assembly 'abacus' { .ver 0:0:0:0 }
.module 'abacus.dll'

.class public sealed Abacus.DoublePrecision.'Vector3' extends [mscorlib]System.'ValueType'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(float64, float64, float64) { ldnull throw }
    .method public hidebysig static specialname valuetype Abacus.DoublePrecision.'Vector3' 'get_Zero'() { ldnull throw }
    .property valuetype Abacus.DoublePrecision.'Vector3' 'Zero'() { .get valuetype Abacus.DoublePrecision.'Vector3' Abacus.DoublePrecision.'Vector3'::'get_Zero'() }
}

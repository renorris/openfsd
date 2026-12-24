/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* sample-lib.dll: a C++ library of the sample client (client.cpp), hooked by its decorated name. */
#define SAMPLE_LIB_BUILD
#include "lib.h"

double Scaler::scale(double v) { return v * factor; }

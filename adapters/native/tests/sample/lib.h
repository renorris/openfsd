/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
#ifndef SAMPLE_LIB_H
#define SAMPLE_LIB_H

#ifdef SAMPLE_LIB_BUILD
#define SAMPLE_API __declspec(dllexport)
#else
#define SAMPLE_API __declspec(dllimport)
#endif

class SAMPLE_API Scaler {
  public:
    double factor;
    double scale(double v);
};

#endif

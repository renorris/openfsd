/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
#ifndef SAMPLE_LIB_H
#define SAMPLE_LIB_H

#ifdef SAMPLE_LIB_BUILD
#define SAMPLE_API __declspec(dllexport)
#else
#define SAMPLE_API __declspec(dllimport)
#endif

/* Called when the library is unloaded with the process, after the last code of the program itself. */
extern "C" SAMPLE_API void sample_at_exit(void (*fn)(void));

class SAMPLE_API Scaler {
  public:
    double factor;
    double scale(double v);
};

#endif

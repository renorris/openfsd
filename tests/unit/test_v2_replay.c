/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The motion contract end to end: tools/motion-replay.c's acceptance check
 * (synthetic corpus, sender filter, 2% lossy link, receiver; docs
 * protocol-v2-motion.md, "Acceptance"), and the conformance vectors in
 * tests/fixtures/v2/motion/ are exactly what the tool generates. */
#define MOTION_REPLAY_NO_MAIN
#include "../../tools/motion-replay.c"

#include "harness.h"
#include "suites.h"

/* Copy a temporary file to stderr (the report of a failed check). */
static void dump(FILE *fp)
{
    char line[512];
    rewind(fp);
    while (fgets(line, sizeof line, fp) != NULL)
        fputs(line, stderr);
}

/* 1 if what was written to tmp equals the file at path, byte for byte. */
static int same_file(FILE *tmp, const char *path)
{
    FILE *fp = fopen(path, "rb");
    int a, b, line = 1;
    if (fp == NULL)
        return 0;
    rewind(tmp);
    do {
        a = getc(tmp);
        b = getc(fp);
        if (a == '\n')
            line++;
    } while (a == b && a != EOF);
    fclose(fp);
    if (a != b)
        t_fail(__FILE__, __LINE__, "%s differs from the generator at line %d (run make motion-vectors)", path, line);
    return a == b;
}

void suite_v2_replay(void)
{
    mr_opts o;
    FILE *tmp;

    T_CASE("v2 motion acceptance at 2% loss (synthetic corpus)");
    opts_default(&o);
    tmp = tmpfile();
    T_ASSERT(tmp != NULL);
    if (tmp != NULL) {
        int pass = replay_run(&o, tmp);
        T_ASSERT(pass);
        if (!pass)
            dump(tmp);
        fclose(tmp);
    }

    T_CASE("v2 motion acceptance holds for other seeds");
    o.seed = 7;
    tmp = tmpfile();
    if (tmp != NULL) {
        int pass = replay_run(&o, tmp);
        T_ASSERT(pass);
        if (!pass)
            dump(tmp);
        fclose(tmp);
    }

    T_CASE("v2 conformance vectors match the generator");
    tmp = tmpfile();
    if (tmp != NULL) {
        write_model_vectors(tmp);
        T_ASSERT(same_file(tmp, "tests/fixtures/v2/motion/model.tsv"));
        fclose(tmp);
    }
    tmp = tmpfile();
    if (tmp != NULL) {
        write_filter_vectors(tmp);
        T_ASSERT(same_file(tmp, "tests/fixtures/v2/motion/filter.tsv"));
        fclose(tmp);
    }
}

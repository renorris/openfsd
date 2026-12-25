/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* File names for the file dialog (src/gui/filelist.c). */
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "gui/filelist.h"

static void test_ext(void)
{
    static const char all[] = ".airport.json .apt";
    char z[64], small[12];
    T_EQ_INT((int)fl_ext("EIDW.airport.json", all), 13);
    T_EQ_INT((int)fl_ext("eidw.APT", all), 4);
    T_EQ_INT((int)fl_ext("notes.json", all), 0);
    T_EQ_INT((int)fl_ext(".apt", all), 0); /* nothing before it */
    T_ASSERT(fl_with_ext("EIDW", all, ".airport.json", z, sizeof z) == 0);
    T_EQ_STR(z, "EIDW.airport.json");
    T_ASSERT(fl_with_ext("EIDW.airport.json", all, ".airport.json", z, sizeof z) == 0);
    T_EQ_STR(z, "EIDW.airport.json");
    T_ASSERT(fl_with_ext("EIDW.airport.json", all, ".apt", z, sizeof z) == 0);
    T_EQ_STR(z, "EIDW.apt");
    T_ASSERT(fl_with_ext("v1.2", all, ".apt", z, sizeof z) == 0);
    T_EQ_STR(z, "v1.2.apt");
    T_ASSERT(fl_with_ext("EIDW", all, ".airport.json", small, sizeof small) == -1);
}

static const char *join(const char *dir, const char *name, int win)
{
    static char z[200];
    return fl_join(dir, name, win, z, sizeof z) == 0 ? z : "(none)";
}

static const char *up(const char *path, int win)
{
    static char z[200];
    return fl_parent(path, win, z, sizeof z) == 0 ? z : "(none)";
}

static void test_paths(void)
{
    char t[8];
    T_EQ_STR(join("/home/me", "a.apt", 0), "/home/me/a.apt");
    T_EQ_STR(join("/home/me/", "../x/./b", 0), "/home/x/b");
    T_EQ_STR(join("/home/me", "/etc//x/", 0), "/etc/x");
    T_EQ_STR(join("/", "../../..", 0), "/");
    T_EQ_STR(join("/a", "b\\c", 0), "/a/b\\c");
    T_EQ_STR(join("C:\\Users\\me", "x/y", 1), "C:\\Users\\me\\x\\y");
    T_EQ_STR(join("C:\\Users\\me", "D:", 1), "D:\\");
    T_EQ_STR(join("C:\\Users\\me", "..\\..\\..\\..", 1), "C:\\");
    T_EQ_STR(join("\\\\srv\\share\\dir", "..\\..\\a", 1), "\\\\srv\\share\\a");
    T_EQ_INT(fl_join("/home", "a/long/one", 0, t, sizeof t), -1);
    T_EQ_STR(up("/home/me/a.apt", 0), "/home/me");
    T_EQ_STR(up("/home", 0), "/");
    T_EQ_STR(up("/", 0), "(none)");
    T_EQ_STR(up("C:\\x", 1), "C:\\");
    T_EQ_STR(up("C:\\", 1), "(none)");
    T_EQ_STR(up("\\\\srv\\share\\x", 1), "\\\\srv\\share\\");
    T_EQ_STR(fl_leaf("/home/me/a.apt", 0), "a.apt");
    T_EQ_STR(fl_leaf("C:\\a/b.air", 1), "b.air");
    T_EQ_STR(fl_leaf("b.air", 0), "b.air");
    T_ASSERT(fl_absolute("/x", 0) && !fl_absolute("x", 0) && fl_absolute("c:/x", 1) && !fl_absolute("/x", 1));
    T_EQ_INT((int)fl_dir_part("sub/di", 0), 4);
    T_EQ_INT((int)fl_dir_part("sub\\di", 0), 0);
    T_EQ_INT((int)fl_dir_part("sub\\di", 1), 4);
    T_ASSERT(fl_name_ok("EIDW easy.scenario.json") && !fl_name_ok("a/b") && !fl_name_ok("") && !fl_name_ok("x.") &&
          !fl_name_ok("NUL") && !fl_name_ok("con.apt") && fl_name_ok("cone.apt") && !fl_name_ok("what?"));
    T_EQ_INT(fl_fit("tower.scenario.json", "tower.scenario.json", ".scenario.json .air"), 3);
    T_EQ_INT(fl_fit("tower.scenario.json", "TOWER", ".scenario.json .air"), 2);
    T_EQ_INT(fl_fit("tower 2.scenario.json", "tower", ".scenario.json .air"), 1);
    T_EQ_INT(fl_fit("my-tower.scenario.json", "tower", ".scenario.json .air"), 0);
    T_ASSERT(fl_has("EIDW.apt", "idw") && fl_has("x", "") && !fl_has("EIDW", "idwx"));
}

static void test_sort(void)
{
    static const char *const want[] = {"Alpha", "zoo", "eidw2.apt", "EIDW10.apt", "KATL.apt"};
    fl_list l;
    int i;
    memset(&l, 0, sizeof l);
    T_EQ_INT(fl_add(&l, "KATL.apt", 0, 1, 30), 0);
    T_EQ_INT(fl_add(&l, "zoo", 1, 0, 5), 0);
    T_EQ_INT(fl_add(&l, "EIDW10.apt", 0, 1, 20), 0);
    T_EQ_INT(fl_add(&l, "Alpha", 1, 0, 1), 0);
    T_EQ_INT(fl_add(&l, "eidw2.apt", 0, 1, 40), 0);
    T_EQ_INT(fl_add(&l, "", 0, 1, 40), -1);
    fl_sort(&l, FL_BY_NAME);
    for (i = 0; i < 5; i++)
        T_EQ_STR(l.v[i].name, want[i]);
    fl_sort(&l, FL_BY_TIME);
    T_EQ_STR(l.v[0].name, "zoo");
    T_EQ_STR(l.v[2].name, "eidw2.apt");
    T_EQ_STR(l.v[4].name, "EIDW10.apt");
    fl_free(&l);
}

void suite_gui_filelist(void)
{
    T_CASE("filelist: ext");
    test_ext();
    T_CASE("filelist: paths");
    test_paths();
    T_CASE("filelist: sort");
    test_sort();
}

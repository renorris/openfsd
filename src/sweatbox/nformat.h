/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: the parts of native.c, which reads and writes
 * openfsd's own airport and scenario files. PURE. */
#ifndef OPENFSD_SWEATBOX_NFORMAT_H
#define OPENFSD_SWEATBOX_NFORMAT_H

#include "sweatbox/air.h"
#include "sweatbox/njson.h"
#include "sweatbox/text.h"

#define NF_AIRPORT "openfsd airport"
#define NF_SCENARIO "openfsd scenario"
#define NF_PAVEMENT "pavement"
#define NF_BY_ITSELF "by itself" /* "run" of an airport where nobody works */
#define NF_MODEL_YEAR 2025.0  /* of the magnetic model: a file without a variation reads the same every day */

/* The words of the files, in the order of SBX_USE_*, SBX_HOLD_* and the letters. */
enum { NF_USES = 5, NF_HOLDS = 3, NF_RULES = 4, NF_ENGINES = 4 };
extern const char *const nf_uses[];
extern const char *const nf_holds[];
extern const char *const nf_rules[];
extern const char nf_rule_letters[];
extern const char *const nf_engines[];
extern const char nf_engine_letters[];

/* The object at `root` in d, a freshly read document. 0, or -1 (no memory), with *a empty. */
int nf_read_airport(nj_doc *d, int root, sbx_apt *a);
int nf_read_scenario(nj_doc *d, sbx_air *a);
/* Can this openfsd read the object at tok, of a format that it knows up to that version? Else 0 and an issue. */
int nf_version_ok(nj_doc *d, int tok, int most);

/* Is there more in its plan than the rules? */
int nf_filed(const sbx_acdef *d);
/* What the magnetic model says for an airport. */
double nf_model_variation(const sbx_apt *a);

/* As plain JSON, an element of whatever b has open. 0 or -1. */
int nf_put_airport(const sbx_apt *a, buf *b);
int nf_put_scenario(const sbx_air *a, buf *b);

#endif

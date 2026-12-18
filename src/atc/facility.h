/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The facility model: one ARTCC document (JSON) read into the parts the
 * nas engine works with: the facility tree (three levels: the ARTCC, its
 * terminal facilities, their towers), positions with callsign, radio name
 * and frequency, STARS areas, TCPs (with their default consolidation
 * parent) and code banks, ERAM sectors, visibility centres and the video
 * map catalogue. The document itself is kept as it came, to be served as
 * it is.
 *
 * No I/O, no globals; the arrays belong to the nas_artcc and are freed with
 * it. Strings that do not fit their fields make the document invalid
 * rather than being cut (an id cut short would name something else).
 */
#ifndef OPENFSD_ATC_FACILITY_H
#define OPENFSD_ATC_FACILITY_H

#include <stddef.h>
#include <stdint.h>

#define NAS_ID_MAX 47
#define NAS_NAME_MAX 95
#define NAS_CS_MAX 15

/* Facility types, in the document's spelling: Artcc, Tracon, AtctRapcon,
 * AtctTracon, Atct. */
enum { NAS_FAC_ARTCC, NAS_FAC_TRACON, NAS_FAC_ATCT_RAPCON, NAS_FAC_ATCT_TRACON, NAS_FAC_ATCT };

typedef struct {
    double lat, lon; /* degrees */
} nas_geo;

typedef struct {
    char id[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1];
    uint8_t type;           /* NAS_FAC_* */
    int parent;             /* index of the parent facility, -1 for the root */
    int stars;              /* has a STARS adaptation (areas, TCPs, banks) */
    int eram;               /* has an ERAM adaptation */
    int has_tower;          /* tower location (ASDE-X or tower cab) */
    nas_geo tower;
    int has_asdex;          /* an ASDE-X adaptation: */
    int asdex_range_nm;     /*   targets within this distance of the tower */
    int asdex_ceiling_ft;   /*   and up to this altitude (feet MSL) */
    int asdex_dest_fix;     /*   no fix rule matches: the destination is the fix */
    size_t rcfg0, nrcfg;    /*   safety logic runway configurations: nas_artcc.rcfg[rcfg0 ..) */
    size_t slpos0, nslpos;  /*   safety logic positions: nas_artcc.slpos[slpos0 ..) */
    char asdex_default_pos[NAS_ID_MAX + 1]; /* the position always enabled ("" none) */
    int has_cab;            /* a tower cab adaptation: */
    int cab_ceiling_ft;     /*   aircraft up to this altitude (feet MSL) */
    int has_said;           /* a Saab SAID adaptation: */
    nas_geo said_tower;     /*   its tower location */
    int said_dest_fix;      /*   no fix rule matches: the destination is the fix */
    int has_strips;         /* a flight strips adaptation (bays in nas_artcc.bay): */
    int strips_arrivals;    /*   arrival strips are printed */
    int strips_sep_printers; /*  arrivals print on their own printer */
    int has_tdls;           /* a TDLS (departure clearance) adaptation */
    size_t tdls0, ntdls;    /*   its SID transitions: nas_artcc.tdls[tdls0 ..) */
    int tdls_nopc;          /*   its operational configurations */
    char tdls_def_trans[NAS_ID_MAX + 1]; /* the default transition's id ("" none) */
    size_t nbr0, nnbr;      /* neighbouring facility ids: nas_artcc.ids[nbr0 .. nbr0 + nnbr) */
    size_t iapt0, niapt;    /* internal airports (STARS, or ERAM for the ARTCC): ids[iapt0 ..) */
    size_t ref0, nref;      /* ERAM reference fixes: ids[ref0 ..) */
    size_t coord0, ncoord;  /* ERAM coordination fixes: ids[coord0 ..) */
    int ca_floor_ft;        /* ERAM conflict alert floor (feet; 0 none) */
    int allow4;             /* STARS: four-character scratchpads */
    int autoconsol;         /* STARS: automatic consolidation (the default when the document has no say) */
    size_t ts0, nts;        /* STARS terminal sectors: ids[ts0 ..) */
    int recat;              /* STARS: consolidated wake turbulence (CWT) categories */
} nas_fac;

/* An ERAM airport's one-character id (field E, route display). */
typedef struct {
    char airport[NAS_ID_MAX + 1];
    char c;
} nas_apt_char;

/* An ERAM ASR site: reduced separation applies in its coverage. */
typedef struct {
    char id[NAS_ID_MAX + 1];
    nas_geo loc;
    int range_nm, ceiling_ft;
} nas_asr;

/* How the ERAM adaptation names a STARS facility (handoffs, field E). */
typedef struct {
    char facility[NAS_ID_MAX + 1];
    char stars_id[8];
    char single;            /* 0 none */
} nas_nbr_stars;

/* A position outside the network of ARTCCs, keyed by radio and callsign. */
typedef struct {
    char facility[NAS_ID_MAX + 1], acc[NAS_ID_MAX + 1];
    char prefix[16], suffix[8], sector[8], letter[2];
    uint32_t hz;
} nas_foreign;

/* A STARS facility's handoff number for another facility. */
typedef struct {
    int fac;                /* the STARS facility it belongs to */
    char facility[NAS_ID_MAX + 1];
    int number;
} nas_handoff_id;

/* A flight strip bay of a facility. */
typedef struct {
    int fac;
    char id[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1];
    int racks;              /* 1.. */
    int default_rack;       /* 0-based, -1 none */
} nas_strip_bay;

/* Another facility's bay a facility's strips display shows. */
typedef struct {
    int fac;
    char facility[NAS_ID_MAX + 1];
    char bay[NAS_ID_MAX + 1];
} nas_strip_xbay;

/* A TDLS SID transition: what a filed route's first point selects in the
 * departure clearance (the facility's base list, opc -1, or one of its
 * operational configurations, each with its own SIDs). */
#define NAS_TDLS_NAME_MAX 32
typedef struct {
    int fac;
    int opc;                                /* -1: the base list */
    char opc_id[NAS_ID_MAX + 1];
    char sid[NAS_TDLS_NAME_MAX + 1], trans[NAS_TDLS_NAME_MAX + 1];
    char trans_id[NAS_ID_MAX + 1];
    char first[NAS_TDLS_NAME_MAX + 1];      /* its first route point ("" none) */
} nas_tdls_tr;

/* An ASDE-X safety logic runway configuration: the runway ends active for
 * arrivals and departures (ids[arr0 ..), ids[dep0 ..)) and its land and
 * hold short pairs (nas_artcc.lahso[lahso0 ..)). */
typedef struct {
    int fac;
    char id[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1];
    size_t arr0, narr, dep0, ndep;
    size_t lahso0, nlahso;
} nas_rwy_cfg;

/* Land and hold short: arrivals on runway end arr hold short of hold (a
 * runway, by its id or either end, or a taxiway). */
typedef struct {
    char arr[16];
    char hold[NAS_ID_MAX + 1];
} nas_lahso;

/* An ASDE-X safety logic position: its runways (ids[rw0 ..), "4L-22R"). */
typedef struct {
    int fac;
    char id[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1];
    size_t rw0, nrw;
} nas_sl_pos;

/* An ASDE-X or SAID fix rule: a route that contains pattern ('#' any
 * digit) gives the data block's fix. */
typedef struct {
    int fac;
    int said;               /* from the SAID adaptation (else ASDE-X) */
    char pattern[NAS_ID_MAX + 1];
    char fix[8];
} nas_fix_rule;

typedef struct {
    char id[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1];
    char radio_name[NAS_NAME_MAX + 1];
    char callsign[NAS_CS_MAX + 1];
    uint32_t freq_hz;
    int fac;                /* facility index */
    int starred;
    int has_eram;           /* ERAM position: eram_sector */
    char eram_sector[NAS_ID_MAX + 1];
    int has_stars;          /* STARS position: area, colour set, TCP */
    char area[NAS_ID_MAX + 1];
    char color_set[8];
    char tcp[NAS_ID_MAX + 1];
} nas_pos;

typedef struct {
    char id[NAS_ID_MAX + 1];
    int subset;
    char sector[16];
    char parent[NAS_ID_MAX + 1]; /* default consolidation target, "" for none */
    char terminal[8];       /* terminal sector, "" none */
    int fac;
} nas_tcp;

/* Flight types of STARS adaptation, by their one-letter code. */
#define NAS_FT_ANY '*'
#define NAS_FT_ARRIVAL 'A'
#define NAS_FT_DEPARTURE 'P'
#define NAS_FT_OVERFLIGHT 'E'

/* A STARS configuration plan. */
typedef struct {
    int fac;
    char id[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1];
} nas_cfg_plan;

/* A receiving TCP of a coordination channel. */
typedef struct {
    char tcp[NAS_ID_MAX + 1];
    int auto_ack;
} nas_coord_recv;

/* A STARS list; coordination lists have a channel. */
typedef struct {
    int fac;
    char id[8];
    char title[NAS_NAME_MAX + 1];
    int entries;            /* lines shown */
    int persistent;
    int channel;            /* a coordination channel: */
    char airport[NAS_ID_MAX + 1]; /* departure or destination, "" any */
    char ftype;             /* NAS_FT_* */
    size_t send0, nsend;    /* sending TCP ids: nas_artcc.ids[send0 ..) */
    size_t recv0, nrecv;    /* receivers: nas_artcc.crecv[recv0 ..) */
} nas_slist;

/* An implied compound command. */
typedef struct {
    int fac;
    char cmd[16];
    char plan[NAS_ID_MAX + 1];  /* configuration plan, "" any */
    char entry[8], exit[8];     /* coordination fixes, "" any */
    char ftype;
    int has_sp1, has_sp2;
    char sp1[8], sp2[8];
    int local_leader, global_leader; /* 1..9, 0 none */
} nas_icc;

/* Route-based coordination: a SID (or STAR) whose id matches route (with
 * '#' any digit) leaves (or enters) at one of its fixes. */
typedef struct {
    int fac;
    int star;
    char route[NAS_ID_MAX + 1];
    size_t fix0, nfix;      /* nas_artcc.rbcfix[fix0 ..) */
} nas_rbc;

typedef struct {
    char fix[8];            /* the adapted coordination fix */
    char ref[NAS_ID_MAX + 1]; /* the route element that selects it, "" any */
} nas_rbc_fix;

/* A STARS scratchpad rule. */
typedef struct {
    int fac;
    int secondary;
    size_t apt0, napt;      /* airports: nas_artcc.ids[apt0 ..) */
    char pattern[NAS_ID_MAX + 1];
    int has_min, has_max;
    int min, max;           /* hundreds of feet */
    char tmpl[16];
} nas_sp_rule;

/* A STARS fix's entry and exit abbreviations. */
typedef struct {
    int fac;
    char id[NAS_ID_MAX + 1];
    char entry[8], exit[8];
} nas_stars_fix;

#define NAS_TOWER_LISTS 3

typedef struct {
    char id[NAS_ID_MAX + 1];
    char name[NAS_NAME_MAX + 1];
    int fac;
    int has_center;
    nas_geo center;
    int range_nm;
    size_t ssa0, nssa;      /* SSA airports: nas_artcc.ids[ssa0 ..) */
    int ntwr;               /* tower lists: airport and range (nm); the first */
    char twr_apt[NAS_TOWER_LISTS][NAS_ID_MAX + 1]; /*   is the primary airport */
    int twr_range[NAS_TOWER_LISTS];
} nas_area;

/* An ATPA approach volume of a STARS facility. */
typedef struct {
    int fac;
    char id[NAS_ID_MAX + 1];       /* the volume id */
    char airport[NAS_ID_MAX + 1];
    nas_geo thr;                   /* the runway threshold's midpoint */
    int mag_hdg;                   /* the runway's magnetic heading */
    int max_dev;                   /* degrees a ground track may differ from it */
    double length_nm;
    int width_l_ft, width_r_ft;    /* left and right of the centreline, seen on final */
    int floor_ft, ceiling_ft;
    int rs_on;                     /* 2.5 nm reduced separation ... */
    double rs_nm;                  /* ... within this distance of the threshold */
    size_t sp0, nsp;               /* scratchpad entries: nas_artcc.atpasp[sp0 ..) */
    size_t td0, ntd;               /* TCP displays: nas_artcc.atpatcp[td0 ..) */
    size_t ex0, nex;               /* excluded TCPs: nas_artcc.ids[ex0 ..) */
} nas_atpa_vol;

/* An ATPA scratchpad entry: tracks with it are excluded, or ineligible for
 * a cone (they still lead). */
typedef struct {
    char entry[16];
    int sp2;                       /* in scratchpad 2 (else 1) */
    int ineligible;
} nas_atpa_sp;

/* A TCP that shows a volume's cones: alert and warning cones, and monitor
 * cones too when monitor is set. */
typedef struct {
    char tcp[NAS_ID_MAX + 1];
    int monitor;
} nas_atpa_tcp;

/* A transponder code bank, as octal values (the document writes the four
 * digits as a decimal number: 4601 is 04601). */
enum { NAS_BANK_ANY, NAS_BANK_IFR, NAS_BANK_VFR };                    /* STARS type */
enum { NAS_BANK_INTERNAL, NAS_BANK_EXTERNAL, NAS_BANK_MILITARY, NAS_BANK_SPECIAL }; /* ERAM category */
typedef struct {
    int fac;
    int eram;               /* from the ERAM adaptation (else STARS) */
    uint16_t first, last;
    uint8_t type;           /* STARS: NAS_BANK_ANY/IFR/VFR */
    uint8_t category;       /* ERAM: NAS_BANK_INTERNAL.. */
    uint8_t priority;       /* ERAM: 0 primary, 1 secondary, 2 tertiary */
    int subset;             /* -1 none */
} nas_bank;

typedef struct {
    char id[NAS_ID_MAX + 1];
    char nas_id[8];          /* one letter or so: the ERAM nasId, else the id's first letter */
    char name[NAS_NAME_MAX + 1];
    char updated[40];        /* lastUpdatedAt, as the document writes it */
    char *doc;               /* the document */
    size_t doc_len;
    long long doc_mtime;     /* its file's, when it was read (0: built in) */
    nas_fac *fac;
    size_t nfac;
    nas_pos *pos;
    size_t npos;
    nas_tcp *tcp;
    size_t ntcp;
    nas_area *area;
    size_t narea;
    nas_bank *bank;
    size_t nbank;
    nas_geo *vis;            /* visibility centres */
    size_t nvis;
    char (*vmap)[NAS_ID_MAX + 1]; /* video map ids */
    size_t nvmap;
    nas_fix_rule *fixr;      /* ASDE-X and SAID fix rules, in document order */
    size_t nfixr;
    nas_strip_bay *bay;      /* flight strip bays, in document order */
    size_t nbay;
    nas_strip_xbay *xbay;
    size_t nxbay;
    char (*ids)[NAS_ID_MAX + 1]; /* id lists of the facilities (nas_fac nbr0, iapt0, ...) */
    size_t nids;
    nas_apt_char *aptc;     /* ERAM airport single characters */
    size_t naptc;
    nas_asr *asr;           /* ERAM ASR sites */
    size_t nasr;
    nas_handoff_id *hoid;   /* STARS handoff ids */
    size_t nhoid;
    nas_nbr_stars *nbrs;    /* ERAM: neighbouring STARS configurations */
    size_t nnbrs;
    nas_foreign *foreign;
    size_t nforeign;
    nas_cfg_plan *cfgp;     /* STARS configuration plans, in document order */
    size_t ncfgp;
    nas_slist *slist;       /* STARS lists */
    size_t nslist;
    nas_coord_recv *crecv;  /* coordination channel receivers */
    size_t ncrecv;
    nas_icc *icc;           /* implied compound commands */
    size_t nicc;
    nas_rbc *rbc;           /* route-based coordinations */
    size_t nrbc;
    nas_rbc_fix *rbcfix;
    size_t nrbcfix;
    nas_sp_rule *sprule;    /* scratchpad rules, primary then secondary as written */
    size_t nsprule;
    nas_stars_fix *sfix;    /* STARS fixes with entry or exit abbreviations */
    size_t nsfix;
    nas_atpa_vol *atpa;     /* ATPA volumes, in document order */
    size_t natpa;
    nas_atpa_sp *atpasp;
    size_t natpasp;
    nas_atpa_tcp *atpatcp;
    size_t natpatcp;
    nas_tdls_tr *tdls;      /* TDLS SID transitions, in document order */
    size_t ntdls;
    nas_rwy_cfg *rcfg;      /* ASDE-X runway configurations, in document order */
    size_t nrcfg;
    nas_lahso *lahso;
    size_t nlahso;
    nas_sl_pos *slpos;      /* ASDE-X safety logic positions, in document order */
    size_t nslpos;
} nas_artcc;

const nas_foreign *nas_foreign_position(const nas_artcc *a, const char *callsign, uint32_t hz);

/* Read a document (copied). 0, or -1 with a reason in err. */
/* Text without printf: out gets the C strings up to the NULL that ends the
 * list, cut to fit cap (always NUL-terminated). */
void nas_cat(char *out, size_t cap, ...);
/* v in decimal, zero-padded to width digits (0: as is); -1 if it does
 * not fit (out is then ""). */
int nas_dec(char *out, size_t cap, long long v, int width);
/* v as 16 lowercase hex digits. */
void nas_hex64(char out[17], uint64_t v);

int nas_artcc_parse(nas_artcc *a, const char *doc, size_t n, char *err, size_t cap);
void nas_artcc_free(nas_artcc *a);

/* Lookups: an index or -1, or a pointer or NULL. */
int nas_artcc_facility(const nas_artcc *a, const char *id);
const nas_pos *nas_artcc_position(const nas_artcc *a, const char *id);
const nas_tcp *nas_artcc_tcp(const nas_artcc *a, const char *id);
int nas_artcc_tcp_index(const nas_artcc *a, const char *id);
const nas_area *nas_artcc_area(const nas_artcc *a, int fac, const char *id);
/* The position a controller with this callsign works: the one whose
 * callsign matches (letter case ignored); of several, the one on freq_hz
 * (0: the first). */
const nas_pos *nas_artcc_by_callsign(const nas_artcc *a, const char *callsign, uint32_t freq_hz);
/* The facility whose STARS adaptation fac uses: fac itself, or the
 * terminal facility above it. -1 if none. */
int nas_artcc_stars_facility(const nas_artcc *a, int fac);
int nas_artcc_video_map(const nas_artcc *a, const char *id);
/* A facility's ASDE-X runway configuration or safety logic position by id:
 * NULL if none. */
const nas_rwy_cfg *nas_artcc_rwy_cfg(const nas_artcc *a, int fac, const char *id);
const nas_sl_pos *nas_artcc_sl_pos(const nas_artcc *a, int fac, const char *id);
/* A facility's strip bay by id: NULL if none. */
const nas_strip_bay *nas_artcc_bay(const nas_artcc *a, int fac, const char *id);

/* Is airport id (FAA or ICAO form, as the document writes it) internal
 * to facility fac (its STARS or ERAM adaptation)? */
int nas_artcc_internal_airport(const nas_artcc *a, int fac, const char *id);
/* Is id one of fac's neighbouring facilities? */
int nas_artcc_neighbour(const nas_artcc *a, int fac, const char *id);

/* A STARS facility's list by id; NULL if none. */
const nas_slist *nas_artcc_list(const nas_artcc *a, int fac, const char *id);
/* The configuration plan a terminal sector starts with: the facility's
 * first plan ("" none). */
const char *nas_artcc_default_plan(const nas_artcc *a, int fac);
/* Does a route element match a pattern ('#' any digit)? */
int nas_route_pattern(const char *pattern, const char *element);

/* The primary airport of a STARS facility's area (its first tower list):
 * "" none. area NULL: the facility's first area that has one. */
const char *nas_artcc_primary_airport(const nas_artcc *a, int stars_fac, const nas_area *area);
/* Is id one of the SSA airports of an area of STARS facility fac (FAA or
 * ICAO as written)? */
int nas_artcc_ssa_airport(const nas_artcc *a, int fac, const char *id);

/* A TCP's text: subset and sector ("1A"). */
void nas_tcp_text(const nas_tcp *t, char out[24]);

/* Consolidation of a STARS facility's TCPs. open[i] (one per a->tcp) says
 * whether TCP i is staffed. Each TCP that is not staffed goes to the first
 * staffed TCP up its chain of default consolidation parents: owner[i] is
 * that TCP's index, or -1 (staffed itself, or nobody up the chain is).
 * TCPs of other facilities get -1. */
void nas_consolidate(const nas_artcc *a, int stars_fac, const unsigned char *open, int *owner);

/* Where a position looks from and how far (nm), for the v2 view: a STARS
 * area's centre and range, a tower's location, or the ARTCC's first
 * visibility centre. */
void nas_position_view(const nas_artcc *a, const nas_pos *p, nas_geo *center, int *range_nm);

/* FSD facility code (0 OBS .. 6 CTR) for a callsign, by its suffix, else by
 * the facility type. */
int nas_facility_code(const nas_artcc *a, const nas_pos *p, const char *callsign);

/* ---- code banks -------------------------------------------------------------------------- */

typedef struct {
    uint16_t first, last;   /* octal values */
} nas_code_range;

/* A bank's codes as ranges appended to r (n so far, at most max); discrete:
 * no code ending in 00. The new count. */
size_t nas_code_bank_ranges(nas_code_range *r, size_t n, size_t max, uint16_t first, uint16_t last, int discrete);
/* The ARTCC's ERAM banks for a flight that stays in it (internal) or
 * leaves it, primary before secondary before tertiary; an ARTCC with none
 * of that category: its others (never military or special use). */
size_t nas_artcc_code_ranges(const nas_artcc *a, int internal, nas_code_range *r, size_t max);
/* Does a flight to dest stay in the ARTCC: an airport of one of its
 * facilities, or one of their internal airports (same: is x the airport y)? */
int nas_artcc_internal_dest(const nas_artcc *a, const char *dest, int (*same)(void *ud, const char *x, const char *y),
                            void *ud);

#endif

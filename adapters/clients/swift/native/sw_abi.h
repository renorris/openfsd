/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* swift's and Qt's exported C++ functions as C function pointers. Nothing here comes from swift's headers: the
 * signatures are those of the export tables, the sizes were read from the DLLs' own type records and are checked
 * against the running program (sw_types.c).
 *
 * MSVC x64: `this` is the first argument. A class returned by value goes to memory of the caller, whose address is
 * the second argument of a member function and the first one of a static function. A class passed by value that is
 * not 1, 2, 4 or 8 bytes long is a pointer to a copy that the callee destroys. bool results are one byte. */
#ifndef SW_ABI_H
#define SW_ABI_H

#include <stddef.h>
#include <stdint.h>

#include "client.h"

#define SW_BOX(name, bytes) typedef union { uint64_t q[((bytes) + 7) / 8]; double d; void *p; } name

typedef uint8_t sw_bool;

/* Qt 6 */
typedef struct { void *d; uint16_t *p; int64_t n; } sw_str;      /* QString */
typedef struct { void *d; void **p; int64_t n; } sw_ptrs;        /* QList<QObject *> */
typedef struct { void *d; sw_str *p; int64_t n; } sw_strs;       /* QList<QString> */
typedef struct { int64_t n; const char *p; } sw_bytes_view;      /* QByteArrayView */
SW_BOX(sw_qtype, 8);
typedef struct { void *d; char *p; int64_t n; } sw_bytes;         /* QByteArray */
SW_BOX(sw_json, 8);
SW_BOX(sw_doc, 8);                                               /* QJsonDocument */
SW_BOX(sw_call, 8);                                              /* QDBusPendingCall */
SW_BOX(sw_call_error, 128);                                      /* QDBusError: smaller */
SW_BOX(sw_time, 8);                                              /* QDateTime */
typedef struct sw_slot {                                         /* QtPrivate::QSlotObjectBase */
    volatile long ref;
    int pad;
    void (*impl)(int which, struct sw_slot *self, void *receiver, void **args, sw_bool *ret);
} sw_slot;

typedef struct { void *d; const float *p; int64_t n; } sw_floats; /* QList<float> */

/* Voice. The library's std::string and std::vector, as MSVC lays them out: only to be read by swift. */
typedef struct { union { char text[16]; const char *p; } u; uint64_t n, cap; } sw_cstr; /* cap 15: in text */
typedef struct { const void *first, *last, *end; } sw_vec;
typedef struct { uint16_t radio; uint32_t hz; float ratio; } sw_heard_on;
typedef struct { sw_cstr from; uint32_t seq; sw_vec opus; sw_bool last; sw_vec on; } sw_heard; /* 20 ms that came in */
typedef struct { uint32_t seq; sw_bytes opus; } sw_spoken;       /* 20 ms of the microphone */
typedef char sw_heard_size[sizeof(sw_heard) == 96 && offsetof(sw_heard, opus) == 0x28 && offsetof(sw_heard, last) == 0x40 &&
                           offsetof(sw_heard, on) == 0x48 && sizeof(sw_heard_on) == 12 && offsetof(sw_spoken, opus) == 8 ? 1 : -1];

/* swift's values */
SW_BOX(sw_unit, 32);
SW_BOX(sw_num, 48);        /* angle, length, speed, frequency, time, latitude, longitude */
SW_BOX(sw_alt, 72);
SW_BOX(sw_heading, 64);
SW_BOX(sw_callsign, 96);
SW_BOX(sw_callsigns, 16);                                        /* a set of them */
SW_BOX(sw_coord, 120);
SW_BOX(sw_elev, 176);
SW_BOX(sw_ground, 24);
SW_BOX(sw_velocity, 64);
SW_BOX(sw_sit, 864);
SW_BOX(sw_xpdr, 20);
SW_BOX(sw_lights, 20);
SW_BOX(sw_engine, 20);
SW_BOX(sw_engines, 40);
SW_BOX(sw_parts, 136);
SW_BOX(sw_aircraft, 1896);
SW_BOX(sw_airport, 40);
SW_BOX(sw_plan_info, 488);
SW_BOX(sw_plan, 1680);
SW_BOX(sw_text, 296);
SW_BOX(sw_texts, 40);
SW_BOX(sw_info, 56);
SW_BOX(sw_user, 248);
SW_BOX(sw_setup, 48);
SW_BOX(sw_eco, 16);
SW_BOX(sw_server, 424);
SW_BOX(sw_status, 16);
SW_BOX(sw_mode, 16);
SW_BOX(sw_msg, 176);
SW_BOX(sw_msgs, 40);
SW_BOX(sw_result, 2048);   /* interpolation result: larger than it is, checked with guard words */

enum { SW_CS_ANY = 0, SW_CS_AIRCRAFT = 1, SW_CS_ATC = 2 };
enum { SW_CONNECTED = 0, SW_CONNECTING = 1, SW_DISCONNECTING = 2, SW_DISCONNECTED = 3 };
enum { SW_XPDR_STANDBY = 0, SW_XPDR_IDENT = 10, SW_XPDR_A = 11, SW_XPDR_C = 12 };
enum { SW_GND_NO = 0, SW_GND_YES = 1 };
enum { SW_GND_NOT_SET = 0, SW_GND_NETWORK = 4 };
enum { SW_ELEV_CACHE = 6 };           /* where a ground elevation is from */
enum { SW_MAGNETIC = 0, SW_TRUE = 1 };
enum { SW_MSL = 0 };
enum { SW_PRESSURE_ALT = 0, SW_TRUE_ALT = 1 };
enum { SW_RULES_VFR = 0, SW_RULES_IFR = 1, SW_RULES_SVFR = 2, SW_RULES_DVFR = 3, SW_RULES_UNKNOWN = 4 };
enum { SW_INFO_ATIS = 1, SW_INFO_METAR = 2 };
enum { SW_SAY_INFO = 1, SW_SAY_WARNING = 2, SW_SAY_ERROR = 3 };
enum { SW_SERVER_FSD = 2 };
enum {
    SW_ASK_UNKNOWN = 0, SW_ASK_VALID_ATC = 1, SW_ASK_CAPS = 2, SW_ASK_COM1 = 3, SW_ASK_NAME = 4, SW_ASK_SERVER = 5,
    SW_ASK_ATIS = 6, SW_ASK_IP = 7, SW_ASK_INF = 8, SW_ASK_PLAN = 9, SW_ASK_CONFIG = 10, SW_ASK_SIMDATA = 11
};
enum { SW_CAP_ATC_INFO = 4, SW_CAP_CONFIG = 8, SW_CAP_GROUND = 16, SW_CAP_MODEL = 32 };
enum { SW_SIM_CONNECTED = 2, SW_SIM_RUNNING = 4, SW_SIM_PAUSED = 8 };
enum { SW_QT_DIRECT = 1, SW_QT_QUEUED = 2, SW_QT_UNIQUE = 0x80 };

/* One pointer per line of sw_targets.h, with the same names. For a hooked function it calls the original. */
typedef struct {
    /* Qt */
    sw_str *(*q_str_utf8)(sw_str *ret, const char *s, int64_t n);
    void (*q_str_dtor)(sw_str *);
    sw_str *(*q_str_ctor)(sw_str *);
    void (*q_json_dtor)(sw_json *);
    sw_time *(*q_dt_from_ms)(sw_time *ret, int64_t ms);
    int64_t (*q_dt_to_ms)(const sw_time *);
    void (*q_dt_dtor)(sw_time *);
    int64_t (*q_now_ms)(void);
    sw_qtype *(*q_type_name)(sw_qtype *ret, sw_bytes_view *name);
    int64_t (*q_type_size)(const sw_qtype *);
    sw_bool (*q_invoke)(void *object, sw_slot *slot, int type, void *ret);
    const sw_ptrs *(*q_children)(const void *object);
    sw_str *(*q_obj_name)(const void *object, sw_str *ret);
    void (*q_obj_set_name)(void *object, const sw_str *);
    void (*q_delete_later)(void *object);
    sw_bool (*q_inherits)(const void *object, const char *class_name);
    void (*q_activate)(void *sender, const void *meta, int local_signal, void **args);
    void (*q_timer_type)(void *timer, int type);
    int (*q_method_offset)(const void *meta);
    int (*q_signal_index)(const void *meta, const char *signature);
    void (*w_set_visible)(void *widget, int on);
    void (*w_set_tooltip)(void *widget, const sw_str *);
    void (*w_set_title)(void *widget, const sw_str *);
    void *(*w_layout)(const void *widget);
    void (*w_set_focus)(void *widget);
    void (*w_tab_order)(void *first, void *second);
    void *(*w_label_ctor)(void *self, void *parent, uint32_t flags);
    void (*w_label_text)(void *label, const sw_str *);
    void (*w_label_format)(void *label, int format);
    void (*w_label_wrap)(void *label, int on);
    void (*w_box_insert)(void *box, int index, void *widget, int stretch, uint32_t alignment);
    int (*w_tabs_index)(const void *tabs, const void *page);
    void (*w_tabs_visible)(void *tabs, int index, int on);
    void (*w_btn_click)(void *button);
    void (*a_set_visible)(void *action, int on);

    /* units and quantities */
    sw_unit *(*u_deg)(sw_unit *), *(*u_rad)(sw_unit *), *(*u_kts)(sw_unit *), *(*u_mps)(sw_unit *), *(*u_ft)(sw_unit *);
    sw_unit *(*u_nm)(sw_unit *), *(*u_mhz)(sw_unit *), *(*u_khz)(sw_unit *), *(*u_s)(sw_unit *), *(*u_min)(sw_unit *);
    void *(*angle_ctor)(sw_num *, double, const sw_unit *);
    void *(*speed_ctor)(sw_num *, double, const sw_unit *);
    void *(*length_ctor)(sw_num *, double, const sw_unit *);
    void *(*freq_ctor)(sw_num *, double, const sw_unit *);
    void *(*time_ctor)(sw_num *, double, const sw_unit *);
    double (*angle_value)(const void *, sw_unit *);
    double (*speed_value)(const void *, sw_unit *);
    double (*length_value)(const void *, sw_unit *);
    double (*freq_value)(const void *, sw_unit *);
    double (*time_value)(const void *, sw_unit *);

    /* aviation values */
    void *(*cs_ctor)(sw_callsign *, const sw_str *, int hint);
    void (*cs_dtor)(sw_callsign *);
    const sw_str *(*cs_string)(const void *callsign);
    void *(*heading_ctor)(sw_heading *, double, int north, const sw_unit *);
    void *(*alt_ctor)(sw_alt *, double, int datum, int type, const sw_unit *);
    void *(*alt_parse)(sw_alt *, const sw_str *, int separators);
    sw_str *(*alt_fp_string)(const void *alt, sw_str *ret);
    void *(*coord_ctor)(sw_coord *, double lat, double lon, double alt_ft);
    void *(*coord_null)(sw_coord *);
    void (*coord_dtor)(sw_coord *);
    void *(*elev_ctor)(sw_elev *);
    void (*elev_dtor)(sw_elev *);
    sw_bool (*elev_is_null)(const void *);
    double (*elev_value)(const void *, const sw_unit *);
    void *(*gnd_ctor)(sw_ground *, int on_ground, int details);
    void *(*gnd_factor_ctor)(sw_ground *, double factor);
    void *(*sit_ctor)(sw_sit *, const sw_callsign *, const sw_coord *, const sw_heading *, const sw_num *pitch,
                      const sw_num *bank, const sw_num *gs, const sw_elev *);
    void *(*sit_copy)(sw_sit *, const void *);
    void (*sit_dtor)(sw_sit *);
    void (*sit_set_gnd)(void *, const sw_ground *);
    void (*sit_set_palt)(void *, const sw_alt *);
    const void *(*sit_callsign)(const void *);
    sw_num *(*sit_lat)(const void *, sw_num *ret);
    sw_num *(*sit_lon)(const void *, sw_num *ret);
    const void *(*sit_alt)(const void *);
    const void *(*sit_palt)(const void *);
    const void *(*sit_pitch)(const void *);
    const void *(*sit_bank)(const void *);
    const void *(*sit_heading)(const void *);
    const void *(*sit_gs)(const void *);
    const void *(*sit_velocity)(const void *);
    sw_bool (*sit_has_velocity)(const void *);
    sw_bool (*sit_on_ground)(const void *);
    sw_bool (*sit_ground_known)(const void *);
    sw_bool (*sit_is_null)(const void *);
    sw_bool (*sit_has_elev)(const void *);
    const void *(*sit_ground_elev)(const void *sit); /* an altitude */
    sw_bool (*sit_set_elev)(void *sit, const sw_alt *, int info, int transferred);
    void (*sit_set_pos)(void *, const sw_coord *);
    void (*sit_set_alt)(void *, const sw_alt *);
    void (*sit_set_heading)(void *, const sw_heading *);
    void (*sit_set_pitch)(void *, const sw_num *);
    void (*sit_set_bank)(void *, const sw_num *);
    void (*sit_set_gs)(void *, const sw_num *);
    void (*sit_set_callsign)(void *, const sw_callsign *);
    sw_alt *(*sit_corrected)(const void *, sw_alt *ret, int drag_to_ground, int *correction);
    void (*sit_set_velocity)(void *, const sw_velocity *);
    void *(*vel_ctor)(sw_velocity *, double, double, double, sw_unit *speed, double, double, double, sw_unit *angle, sw_unit *time);
    void (*ts_set)(void *base, int64_t ms);
    int64_t (*ts_get)(const void *base);
    void (*ts_set_off)(void *base, int64_t ms);
    int64_t (*ts_get_adj)(const void *base);
    void *(*xpdr_ctor)(sw_xpdr *, int code, int mode);
    void *(*lights_ctor)(sw_lights *, int strobe, int landing, int taxi, int beacon, int nav, int logo, int recognition, int cabin);
    sw_bool (*light_strobe)(const sw_lights *), (*light_landing)(const sw_lights *), (*light_taxi)(const sw_lights *);
    sw_bool (*light_beacon)(const sw_lights *), (*light_nav)(const sw_lights *), (*light_logo)(const sw_lights *);
    void *(*engines_ctor)(sw_engines *);
    void (*engines_dtor)(sw_engines *);
    void *(*engine_ctor)(sw_engine *, int number, int on);
    void (*engines_push)(sw_engines *, const sw_engine *);
    void *(*parts_ctor)(sw_parts *, const sw_lights *, int gear, int flaps, int spoilers, const sw_engines *, int on_ground, int64_t ms);
    void (*parts_dtor)(sw_parts *);
    sw_json *(*parts_full_json)(const void *, sw_json *ret);
    sw_lights *(*parts_lights)(const void *, sw_lights *ret);
    sw_bool (*parts_gear)(const void *);
    sw_bool (*parts_spoilers)(const void *);
    int (*parts_flaps)(const void *);
    sw_bool (*parts_ground)(const void *);
    int (*parts_engines)(const void *);
    sw_bool (*parts_engine_on)(const void *, int number);

    /* own aircraft */
    void (*ac_dtor)(sw_aircraft *);
    sw_num *(*ac_lat)(const sw_aircraft *, sw_num *ret);
    sw_num *(*ac_lon)(const sw_aircraft *, sw_num *ret);
    const void *(*ac_alt)(const sw_aircraft *);
    const void *(*ac_pitch)(const sw_aircraft *);
    const void *(*ac_bank)(const sw_aircraft *);
    const void *(*ac_heading)(const sw_aircraft *);
    const void *(*ac_velocity)(const sw_aircraft *);
    const void *(*ac_parts)(const sw_aircraft *);
    int (*ac_xpdr_code)(const sw_aircraft *);
    int (*ac_xpdr_mode)(const sw_aircraft *);
    const void *(*ac_com1)(const sw_aircraft *);
    const void *(*ac_com2)(const sw_aircraft *);
    const sw_str *(*ac_type)(const sw_aircraft *);
    const sw_str *(*ac_airline)(const sw_aircraft *);
    void (*ac_set_pilot)(sw_aircraft *, const sw_user *);
    double (*vel_x)(const void *, sw_unit *);
    double (*vel_y)(const void *, sw_unit *);
    double (*vel_z)(const void *, sw_unit *);
    double (*vel_pitch)(const void *, sw_unit *angle, sw_unit *time);
    double (*vel_roll)(const void *, sw_unit *angle, sw_unit *time);
    double (*vel_heading)(const void *, sw_unit *angle, sw_unit *time);
    sw_num *(*com_active)(const void *, sw_num *ret);
    sw_aircraft *(*aware_aircraft)(const void *aware, sw_aircraft *ret);
    sw_aircraft *(*own_aircraft)(const void *context, sw_aircraft *ret);
    sw_bool (*in_range)(const void *aware, const sw_callsign *);
    sw_bool (*in_this_thread)(const void *object);

    /* flight plan */
    void *(*plan_ctor)(sw_plan *, const sw_callsign *, const sw_plan_info *, const sw_airport *dep, const sw_airport *dest,
                       const sw_airport *alternate, const sw_time *off_planned, const sw_time *off_actual,
                       const sw_num *enroute, const sw_num *fuel, const sw_alt *, const sw_num *tas, int rules,
                       const sw_str *route, const sw_str *remarks);
    void (*plan_dtor)(sw_plan *);
    int (*plan_rules)(const void *);
    sw_plan_info *(*plan_info)(const void *, sw_plan_info *ret);
    const void *(*plan_tas)(const void *);
    const void *(*plan_dep)(const void *);
    const void *(*plan_dest)(const void *);
    const void *(*plan_alt_apt)(const void *);
    const sw_time *(*plan_off_plan)(const void *);
    const sw_time *(*plan_off_actual)(const void *);
    const void *(*plan_altitude)(const void *);
    const void *(*plan_enroute)(const void *);
    const void *(*plan_fuel)(const void *);
    const sw_str *(*plan_route)(const void *);
    const sw_str *(*plan_remarks)(const void *);
    void *(*info_ctor)(sw_plan_info *, sw_str *taken);  /* destroys the string */
    void (*info_dtor)(sw_plan_info *);
    sw_str *(*info_faa)(const sw_plan_info *, sw_str *ret);
    void *(*apt_ctor)(sw_airport *, const sw_str *);
    void (*apt_dtor)(sw_airport *);
    const sw_str *(*apt_string)(const void *);

    /* text, account, status */
    void *(*txt_private)(sw_text *, const sw_str *, const sw_callsign *from, const sw_callsign *to);
    void *(*txt_radio)(sw_text *, const sw_str *, const sw_num *freq, const sw_callsign *from);
    void *(*txt_copy)(sw_text *, const void *);
    void (*txt_dtor)(sw_text *);
    sw_bool (*txt_is_radio)(const void *);
    const sw_str *(*txt_text)(const void *);
    const void *(*txt_to)(const void *);
    const void *(*txt_freq)(const void *);
    void (*txt_mark_sent)(sw_text *);
    void *(*txts_ctor)(sw_texts *, const sw_text *);
    void (*txts_dtor)(sw_texts *);
    int (*txts_size)(const void *);
    const void *(*txts_at)(const void *, int);
    void *(*atis_ctor)(sw_info *, int type, const sw_str *);
    void (*atis_dtor)(sw_info *);
    void *(*user_ctor)(sw_user *, const sw_str *id, const sw_str *name, const sw_str *email, const sw_str *password, const sw_callsign *);
    void (*user_dtor)(sw_user *);
    void *(*setup_ctor)(sw_setup *, uint32_t flags);
    void (*setup_dtor)(sw_setup *);
    const sw_eco *(*eco_private)(void);
    void *(*server_ctor)(sw_server *, const sw_str *name, const sw_str *description, const sw_str *address, int port,
                         const sw_user *, const sw_setup *, const sw_eco *, int type, int accepting);
    void (*server_dtor)(sw_server *);
    void *(*status_ctor)(sw_status *, int);
    int (*status_get)(const sw_status *);
    sw_bool (*mode_observer)(const sw_mode *);
    void *(*msg_ctor)(sw_msg *);
    void *(*msg_text)(sw_msg *, int severity, const sw_str *);
    void (*msg_dtor)(sw_msg *);
    void (*msg_log)(const sw_msg *);

    /* the network client: what it is told */
    void (*n_status)(void *nc, sw_status *);
    sw_status *(*n_get_status)(const void *nc, sw_status *ret);
    sw_mode *(*n_mode)(const void *nc, sw_mode *ret);
    sw_strs *(*n_presets)(const void *nc, sw_strs *ret);
    void (*n_pilot)(void *nc, const sw_sit *, const sw_xpdr *);
    void (*n_config)(void *nc, const sw_str *callsign, const sw_json *, int64_t offset_ms);
    void (*n_pilot_gone)(void *nc, const sw_str *callsign);
    void (*n_atc)(void *nc, const sw_callsign *, const sw_num *freq, const sw_coord *, const sw_num *range);
    void (*n_atc_gone)(void *nc, const sw_str *callsign);
    void (*n_texts)(void *nc, const sw_texts *);
    void (*n_text_merge)(void *nc, const sw_text *);
    void (*n_text_sent)(void *nc, const sw_text *);
    void (*n_plan)(void *nc, const sw_callsign *, const sw_plan *);
    void (*n_name)(void *nc, const sw_str *callsign, const sw_str *name);
    void (*n_caps)(void *nc, const sw_callsign *, uint32_t caps);
    void (*n_com1)(void *nc, const sw_str *callsign, const sw_num *freq);
    void (*n_server)(void *nc, const sw_str *callsign, const sw_str *host);
    void (*n_plane)(void *nc, const sw_str *callsign, const sw_str *aircraft, const sw_str *airline, const sw_str *livery);
    void (*n_plane_model)(void *nc, const sw_callsign *, const sw_str *airline, const sw_str *aircraft,
                          const sw_str *combined, const sw_str *model);
    void (*n_atis)(void *nc, const sw_callsign *, const sw_info *);
    void (*n_atis_logoff)(void *nc, const sw_callsign *, const sw_str *zulu);
    void (*n_valid_atc)(void *nc, const sw_str *callsign, int valid);
    void (*n_kill)(void *nc, const sw_str *reason);
    void (*n_error)(void *nc, const sw_str *);

    /* the network client: what it does */
    void (*h_initiate)(void *nc, void **socket, const sw_str *host);
    void (*h_pending)(void *nc);
    void (*h_disconnect)(void *nc);
    void (*h_simtype)(void *nc, uint32_t simulator);
    void (*h_texts)(void *nc, const sw_texts *);
    void (*h_text_group)(void *nc, int group, const sw_str *);
    void (*h_plan)(void *nc, const sw_plan *);
    void (*h_query)(void *nc, int type, const sw_callsign *, const sw_strs *);
    void (*h_plane_req)(void *nc, const sw_callsign *);
    void (*h_plane_req2)(void *nc, const sw_callsign *);
    void (*h_line)(void *nc, const sw_str *);
    sw_bool (*h_own_situation)(void *simulator, const sw_sit *);
    void (*h_ground)(void *simulator, const void *callsign, const void *model, sw_bool on_ground, const sw_elev *, const void *wheels);
    void (*h_sim_status)(void *simulator, uint32_t status);
    void *(*h_interpolate)(void *self, sw_result *ret, int64_t now_ms, const void *setup, uint32_t number);
    const void *(*setup_callsign)(const void *setup);
    const void *(*res_situation)(const sw_result *);
    const void *(*res_status)(const sw_result *);
    void *(*res_ctor)(sw_result *);
    void (*res_dtor)(sw_result *);
    void (*ist_check)(void *, int interpolated, const void *situation);
    sw_bool (*ist_valid)(const void *);
    sw_bool (*h_can_connect)(const sw_server *, sw_str *message, int timeout_ms);

    /* data feeds and the stored account */
    void *(*h_webdata)(void *self, uint32_t readers, const void *config, void *owner);
    sw_bool (*web_has_data)(const void *web);
    void (*web_read)(void *web); /* tells swift's parts that the aircraft data is there */
    sw_msgs *(*web_load_files)(void *web, sw_msgs *ret, int in_background);
    void (*msgs_dtor)(sw_msgs *);
    sw_server *(*h_last_server)(const void *, sw_server *ret);
    sw_server *(*h_last_vatsim)(const void *, sw_server *ret);
    sw_msg *(*h_set_last)(void *, sw_msg *ret, const sw_server *);
    sw_msg *(*h_set_vatsim)(void *, sw_msg *ret, const sw_server *);
    void (*h_crash_user)(void *, const sw_str *);

    /* lists, JSON, timers and D-Bus */
    void (*q_array_free)(void *d, int64_t object_size, int64_t alignment);
    void *(*q_app)(void);
    void *(*q_bytes_ctor)(sw_bytes *, const char *, int64_t);
    void (*q_bytes_dtor)(sw_bytes *);
    const char *(*q_bytes_data)(const sw_bytes *);
    int64_t (*q_bytes_size)(const sw_bytes *);
    sw_doc *(*q_doc_parse)(sw_doc *ret, const sw_bytes *, void *error);
    void *(*q_doc_ctor)(sw_doc *, const sw_json *);
    sw_json *(*q_doc_object)(const sw_doc *, sw_json *ret);
    sw_bytes *(*q_doc_text)(const sw_doc *, sw_bytes *ret, int format);
    void (*q_doc_dtor)(sw_doc *);
    void (*h_timer_start)(void *timer, int ms);
    void *(*d_error_ctor)(sw_call_error *, int type, const sw_str *);
    void (*d_error_dtor)(sw_call_error *);
    sw_call *(*d_failed)(sw_call *ret, const sw_call_error *);
    sw_call *(*h_dbus_call)(void *interface_, sw_call *ret, const sw_str *method, const void *args);

    /* user interface */
    sw_server *(*h_cur_server)(const void *, sw_server *ret);
    sw_bool (*h_vatsim_tab)(const void *);
    void (*h_login_ui)(void *);
    sw_user *(*h_form_user)(const void *, sw_user *ret);
    void (*h_plan_user)(void *, const sw_user *);
    void (*h_press)(void *);
    void (*h_sim_model)(void *, const void *model);
#define SW_TYPE_MAX 1024 /* an aircraft type: 16 members of 24 bytes at most */
    sw_bool (*w_pick_type)(void *selector, const void *type);
    sw_bool (*w_overlay)(void *frame, const sw_str *html, int64_t ms);
    void *(*type_ctor)(void *, const sw_str *name, const sw_str *kind); /* at most SW_TYPE_MAX bytes */
    void (*type_dtor)(void *);
    const sw_str *(*type_kind)(const void *type);
    sw_bool (*type_ok)(const sw_str *);
    sw_bool (*type_kind_ok)(const sw_str *);
    const void *(*model_type)(const void *model);
    const sw_str *(*model_type_name)(const void *model);
    sw_bool (*cs_ok)(const sw_str *);
    sw_str *(*h_title)(const void *, sw_str *ret, const sw_str *extra, void *widget);
    void (*h_new_version)(void *app, sw_bool only_if_new);
    void (*h_version_list)(void *app);
    void *(*h_metar)(const void *context, void *ret, const void *airport);
    void (*w_act_visible)(void *action, int on);
    void (*w_edit_text)(void *edit, const sw_str *);
    void (*w_line_set)(void *line, const sw_str *);
    sw_str *(*w_line_get)(const void *line, sw_str *ret);
    void (*w_group_title)(void *box, const sw_str *);
    void **(*q_connect)(void **ret, const void *sender, const char *signal, const void *receiver, const char *slot, int type);
    void **(*q_connect_fn)(void **ret, const void *sender, int signal, const void *receiver, sw_slot *slot, int type);
    int (*q_signal_no)(const void *object_private, const char *signal, const void **meta);
    void (*q_single_shot)(int ms, int type, const void *receiver, sw_slot *slot); /* 0: exact */
    const sw_callsign *(*ac_callsign)(const sw_aircraft *);
    const sw_sit *(*ac_situation)(const sw_aircraft *);
    void (*h_add)(void *driver, const sw_aircraft *);
    void (*h_ident)(void *selector);
    int (*h_start_timer)(void *object, int ms, int type);
    int32_t (*xpdr_mode)(const sw_xpdr *);
    sw_bool (*xpdr_set_mode)(sw_xpdr *, int32_t mode);
    sw_bool (*h_cockpit)(void *aware, const void *com1, const void *com2, const sw_xpdr *, const void *who);
    void (*q_conn_dtor)(void **);
    void *(*g_main_window)(void);

    /* voice: vc is swift's voice client, which lives on a thread of its own */
    sw_bool (*v_login)(void *audio);                     /* swift is online: its voice may connect too */
    void (*v_connect)(void *vc, const sw_str *id, const sw_str *password, const sw_str *callsign, const sw_str *client);
    sw_bool (*v_connected)(const void *vc);
    sw_bool (*v_alive)(const void *vc);
    void (*v_mic)(void *vc, const sw_spoken *);          /* every 20 ms while its audio runs, key down or not */
    void (*v_ptt)(void *vc, sw_bool down, const void *who); /* a signal: it has changed */
    void (*v_audio)(void *vc, const void *in, const void *out); /* a signal: its devices run */
    void (*v_effects)(void *vc, sw_bool off);
    void (*v_own)(void *vc, const sw_aircraft *, sw_bool signals);
    void (*v_radios)(void *vc, sw_bool frequencies);
    void (*v_names)(void *vc, const sw_callsigns *com1, const sw_callsigns *com2); /* a signal */
    void (*v_gone)(void *vc);
    void (*v_heard)(void *vc, const sw_heard *);
    void (*v_status)(void *vc, int connected);           /* a signal */
    void (*v_set_ptt)(void *vc, sw_bool down);
    void (*v_block)(void *vc, sw_bool no_transmitting);
    sw_bool (*v_rx_on)(const void *vc, uint16_t radio);
    sw_bool (*v_tx_on)(const void *vc, uint16_t radio);
    sw_bool (*v_loopback)(const void *vc);
    sw_bool (*v_started)(const void *vc);
    void (*v_add)(void *buffer, const sw_floats *);
    int (*v_buffered)(const void *buffer);               /* samples */
    void (*v_rate)(void *encoder, int bits);
    int (*v_codec)(void *opus, int request, ...);
    sw_bool (*v_flag)(const void *settings, int flag);
    void *(*set_ctor)(sw_callsigns *, const sw_strs *, int hint);
    void (*set_dtor)(sw_callsigns *);
    void (*w_line_hint)(void *line, const sw_str *);
} sw_fns;

extern sw_fns sw;

/* The detours, each with exactly the type of what it replaces. */
#define SW_DETOUR(id) __typeof__(*((sw_fns *)0)->id) hk_##id
/* What a gate does once the adapter is off (sw_refuse.c). */
#define SW_REFUSAL(id) __typeof__(*((sw_fns *)0)->id) rf_##id

/* Compares the sizes above with the program's own type records: 0, or -1 and why. */
int sw_check_sizes(char *why, size_t cap);

#endif

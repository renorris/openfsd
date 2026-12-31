/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "app/usage.h"

#include <string.h>

#include "core/textbuf.h"
#include "fsd/server.h"
#include "text/server.h"

typedef struct {
    const char *flag; /* and what is given with it; NULL: a paragraph */
    int at;           /* the column where the text begins */
    text_ref what;    /* NULL: none */
} usage_row;

#define ROWS(out, rows) put_rows((out), (rows), sizeof(rows) / sizeof((rows)[0]))

static void blanks(buf *out, int n)
{
    while (n-- > 0)
        buf_putc(out, ' ');
}

/* Every line of the text begins at the column `at`; the first one is already there. */
static void put_lines(buf *out, int at, const char *text)
{
    const char *nl;
    while ((nl = strchr(text, '\n')) != NULL) {
        buf_put(out, text, (size_t)(nl - text) + 1u);
        blanks(out, at);
        text = nl + 1;
    }
    buf_puts(out, text);
    buf_putc(out, '\n');
}

static void put_paragraph(buf *out, int at, const char *text)
{
    blanks(out, at);
    put_lines(out, at, text);
}

/* A flag that leaves no room for two blanks before the column has its text on the next line. */
static void put_flag(buf *out, const char *flag, int at)
{
    int n = 2 + (int)strlen(flag);
    buf_puts(out, "  ");
    buf_puts(out, flag);
    if (n + 2 > at) {
        buf_putc(out, '\n');
        n = 0;
    }
    blanks(out, at - n);
}

static void put_rows(buf *out, const usage_row *r, size_t n)
{
    for (; n > 0; n--, r++) {
        if (r->flag == NULL) {
            put_paragraph(out, r->at, text_get(text_lang_now, r->what));
        } else if (r->what == NULL) {
            buf_puts(out, "  ");
            buf_puts(out, r->flag);
            buf_putc(out, '\n');
        } else {
            put_flag(out, r->flag, r->at);
            put_lines(out, r->at, text_get(text_lang_now, r->what));
        }
    }
}

static void put_heading(buf *out, const char *text)
{
    buf_puts(out, text);
    buf_putc(out, '\n');
}

static const usage_row options[] = {
    {"--v2-listen ADDR", 20, TR(server_help_options_v2_listen)},
    {"--v2-key PATH", 20, TR(server_help_options_v2_key)},
    {"--v2-public-host HOST", 20, TR(server_help_options_v2_public_host)},
    {"--v2-link-port on|off", 20, TR(server_help_options_v2_link_port)},
    {"--v2-hidden on|off", 20, TR(server_help_options_v2_hidden)},
    {"--update-notice PATH", 20, TR(server_help_options_update_notice)},
    {"--edge-id N", 20, TR(server_help_options_edge_id)},
    {"--v2-logins-per-min N", 20, TR(server_help_options_v2_logins_per_min)},
    {"--v2-max-sessions N", 20, TR(server_help_options_v2_max_sessions)},
    {"--v2-max-per-ip N", 20, TR(server_help_options_v2_max_per_ip)},
    {"--v2-handshakes-per-s N", 20, TR(server_help_options_v2_handshakes_per_s)},
    {"--p2p on|off", 20, TR(server_help_options_p2p)},
    {"--p2p-range-nm N", 20, TR(server_help_options_p2p_range_nm)},
    {"--p2p-peers N", 20, TR(server_help_options_p2p_peers)},
    {"--handoff on|off", 20, TR(server_help_options_handoff)},
    {"--take-over ADDR", 20, TR(server_help_options_take_over)},
    {"--take-over-as ADDR", 20, TR(server_help_options_take_over_as)},
    {"--dns PROGRAM", 20, TR(server_help_options_dns)},
    {"--dns-ttl D", 20, TR(server_help_options_dns_ttl)},
    {"--voice on|off", 20, TR(server_help_options_voice)},
    {"--terrain FILE", 20, TR(server_help_options_terrain)},
    {"--voice-sunspots N", 20, TR(server_help_options_voice_sunspots)},
    {"--flight-plan-relink D", 20, TR(server_help_options_flight_plan_relink)},
    {"--metar-url URL", 20, TR(server_help_options_metar_url)},
    {"--winds-url URL", 20, TR(server_help_options_winds_url)},
    {"--airports MODE", 20, TR(server_help_options_airports)},
    {"--airports-file FILE", 20, TR(server_help_options_airports_file)},
    {"--airports-url URL", 20, TR(server_help_options_airports_url)},
    {"--airports-licence", 20, TR(server_help_options_airports_licence)},
    {"--demo-pilots N", 20, TR(server_help_options_demo_pilots)},
    {"--demo-center LAT,LON", 20, TR(server_help_options_demo_center)},
    {"--sweatbox on|off|auto", 20, TR(server_help_options_sweatbox)},
    {"--sweatbox-min-rating N", 20, TR(server_help_options_sweatbox_min_rating)},
    {"--sweatbox-sessions N", 20, TR(server_help_options_sweatbox_sessions)},
    {"--sweatbox-aircraft N", 20, TR(server_help_options_sweatbox_aircraft)},
    {"--sweatbox-total N", 20, TR(server_help_options_sweatbox_total)},
    {"--sweatbox-library-mb N", 20, TR(server_help_options_sweatbox_library_mb)},
    {"--fsd-legacy ADDR[,ADDR...]", 20, TR(server_help_options_fsd_legacy)},
    {"--fsd ADDR", 20, TR(server_help_options_fsd)},
    {"--http ADDR", 20, TR(server_help_options_http)},
    {"--trusted-proxy IP", 20, TR(server_help_options_trusted_proxy)},
    {"--db PATH|URL", 20, TR(server_help_options_db)},
    {"--store URL", 20, TR(server_help_options_store)},
    {"--workers N", 20, TR(server_help_options_workers)},
    {NULL, 2, TR(server_help_options_no_limits)},
    {"--fsd-max-clients N", 20, TR(server_help_options_fsd_max_clients)},
    {"--fsd-max-per-ip N", 20, TR(server_help_options_fsd_max_per_ip)},
    {"--fsd-logins-per-min N", 20, TR(server_help_options_fsd_logins_per_min)},
    {"--fsd-idle-timeout D", 20, TR(server_help_options_fsd_idle_timeout)},
    {"--fsd-flush-ms N", 20, TR(server_help_options_fsd_flush_ms)},
    {"--fsd-flush-leading 0|1", 20, TR(server_help_options_fsd_flush_leading)},
};

/* (--fsd-tiers is between the two: its text names the tiers.) */
static const usage_row more_options[] = {
    {"--fsd-write-threads N", 20, TR(server_help_options_fsd_write_threads)},
    {"--log-level LVL", 20, TR(server_help_options_log_level)},
    {"--log-file PATH", 20, TR(server_help_options_log_file)},
};

static const usage_row role_options[] = {
    {"--role R", 20, TR(server_help_roles_role)},
    {"--core LINK", 20, TR(server_help_roles_core)},
    {"--edge-keys KEYS", 20, TR(server_help_roles_edge_keys)},
    {"--region NAME", 20, TR(server_help_roles_region)},
    {"--relay-policy P", 20, TR(server_help_roles_relay_policy)},
    {"--margin-nm N", 20, TR(server_help_roles_margin_nm)},
    {NULL, 2, TR(server_help_roles_addresses)},
};

static const usage_row operations[] = {
    {"--metrics-token T", 21, TR(server_help_operations_metrics_token)},
    {"--backup-dir DIR", 21, TR(server_help_operations_backup_dir)},
    {"--backup-interval D", 21, TR(server_help_operations_backup_interval)},
    {"--backup-keep N", 21, TR(server_help_operations_backup_keep)},
    {"--shutdown-grace-ms N", 21, TR(server_help_operations_shutdown_grace_ms)},
    {"--restart-quiet S", 21, TR(server_help_operations_restart_quiet)},
    {NULL, 2, TR(server_help_operations_overload_all)},
    {"--overload-loop-lag-ms N", 21, TR(server_help_operations_overload_loop_lag_ms)},
    {"--overload-store-ms N", 21, TR(server_help_operations_overload_store_ms)},
    {"--overload-queue N", 21, TR(server_help_operations_overload_queue)},
    {"--overload-backlog-mb N", 21, TR(server_help_operations_overload_backlog_mb)},
    {"--overload-shed on|off", 21, TR(server_help_operations_overload_shed)},
    {"--auth-queue N", 21, TR(server_help_operations_auth_queue)},
    {"--service", 21, TR(server_help_operations_service)},
    {"--version, --help", 0, NULL},
    {"--compat", 21, TR(server_help_operations_compat)},
};

static const usage_row cluster_options[] = {
    {"--cluster-id ID", 21, TR(server_help_cluster_cluster_id)},
    {"--node-id N", 21, TR(server_help_cluster_node_id)},
    {"--peers LIST", 21, TR(server_help_cluster_peers)},
    {"--cluster-listen ADDR", 21, TR(server_help_cluster_cluster_listen)},
    {"--cluster-dir DIR", 21, TR(server_help_cluster_cluster_dir)},
    {"--cluster-key PATH", 21, TR(server_help_cluster_cluster_key)},
    {"--cluster-bootstrap", 21, TR(server_help_cluster_cluster_bootstrap)},
    {"--cluster-spare-after D", 21, TR(server_help_cluster_cluster_spare_after)},
    {"--cluster-heartbeat-ms N", 21, TR(server_help_cluster_cluster_heartbeat_ms)},
    {"--cluster-election-ms N", 21, TR(server_help_cluster_cluster_election_ms)},
    {NULL, 2, TR(server_help_cluster_witness)},
};

static const usage_row cluster_commands[] = {
    {"key", 21, TR(server_help_cluster_commands_key)},
    {"seed FILE|URL", 21, TR(server_help_cluster_commands_seed)},
    {"status [--node N]", 21, TR(server_help_cluster_commands_status)},
    {"add SPEC", 21, TR(server_help_cluster_commands_add)},
    {"remove ID", 21, TR(server_help_cluster_commands_remove)},
    {"transfer ID", 21, TR(server_help_cluster_commands_transfer)},
    {"rotate-key", 21, TR(server_help_cluster_commands_rotate_key)},
    {NULL, 2, TR(server_help_cluster_commands_settings)},
};

void usage_cluster(buf *out)
{
    put_heading(out, T(server_help_cluster_heading));
    ROWS(out, cluster_options);
    buf_puts(out, "\n       openfsd cluster key|seed|status|add|remove|transfer|rotate-key [options]\n");
    ROWS(out, cluster_commands);
}

void usage_put(buf *out)
{
    buf tiers;
    put_heading(out, T(server_help_usage));
    ROWS(out, options);
    buf_init(&tiers, 4096);
    buf_textf(&tiers, T(server_help_options_fsd_tiers), FSD_TIERS_DEFAULT);
    buf_putc(&tiers, '\0');
    put_flag(out, "--fsd-tiers SPEC", 20);
    put_lines(out, 20, tiers.err ? "" : tiers.p);
    buf_free(&tiers);
    ROWS(out, more_options);
    buf_putc(out, '\n');
    put_heading(out, T(server_help_roles_heading));
    ROWS(out, role_options);
    put_heading(out, T(server_help_operations_heading));
    ROWS(out, operations);
    buf_puts(out, "\n       openfsd migrate [--dry-run] [--once] [--json] [--password fsd|web]\n"
                  "                       [--set KEY=VALUE]... --db TARGET SOURCE\n");
    put_paragraph(out, 2, T(server_help_migrate));
    buf_puts(out, "\n       openfsd backup [--db PATH] FILE\n");
    put_paragraph(out, 2, T(server_help_backup));
    buf_puts(out, "       openfsd backup --check FILE\n");
    put_paragraph(out, 2, T(server_help_backup_check));
    buf_putc(out, '\n');
    usage_cluster(out);
}

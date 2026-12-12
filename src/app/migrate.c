/* Migration from earlier openfsd releases (see migrate.h). */
#include "app/migrate.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app/settings.h"
#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "store/store.h"
#include "db/legacy.h"

#define LINE_MAX_BYTES (1u << 20) /* one export line; a welcome message is the largest field */
#define LINE_TOKENS 128
#define DETAIL_MAX 100 /* per-account notes listed before "... and N more" */

typedef struct {
    store_user u;
    size_t seq; /* source order, to keep the first of duplicate CIDs */
} user_rec;

typedef struct {
    const char *key;
    size_t cap; /* buffer size in settings_data, terminator included */
} known_key;

#define FIELD_CAP(f) sizeof(((settings_data *)0)->f)
static const known_key known_keys[] = {
    {SETTINGS_KEY_JWT_SECRET, FIELD_CAP(jwt_secret)},   {SETTINGS_KEY_WELCOME, FIELD_CAP(welcome_message)},
    {SETTINGS_KEY_IDENT, FIELD_CAP(server_ident)},      {SETTINGS_KEY_HOSTNAME, FIELD_CAP(server_hostname)},
    {SETTINGS_KEY_LOCATION, FIELD_CAP(server_location)}, {SETTINGS_KEY_BASE_URL, FIELD_CAP(api_base_url)},
};
#define N_KNOWN (sizeof known_keys / sizeof known_keys[0])

typedef struct {
    const migrate_opts *o;
    buf *rep; /* notes, in source order; the report is assembled at the end */
    char kind[128];
    user_rec *users;
    size_t n_users, cap_users;
    char *config[N_KNOWN]; /* malloc'd values, NULL = absent */
    size_t details, details_dropped;
    size_t skipped, no_password, cut_text, bad_rating, dual_hash;
    int oom;
} mig;

/* ---- report ---- */

static void note_begin(mig *m, long long cid)
{
    buf_puts(m->rep, "  CID ");
    buf_put_i64(m->rep, cid);
    buf_puts(m->rep, ": ");
}

/* Per-account detail lines, capped so a bad source can't flood the report. */
static int detail(mig *m)
{
    if (m->details >= DETAIL_MAX) {
        m->details_dropped++;
        return 0;
    }
    m->details++;
    return 1;
}

/* ---- text ---- */

/* Copy `in` into out[cap] as valid UTF-8: control characters become spaces
 * (newlines are kept if allowed, and CRLF becomes LF), invalid bytes
 * become '?', and the text is cut at a character boundary to fit. Returns
 * 1 if anything other than surrounding whitespace was changed. */
static int clean_text(const char *in, char *out, size_t cap, int allow_newline)
{
    const unsigned char *p = (const unsigned char *)in;
    size_t o = 0, start, end;
    int changed = 0;
    while (*p) {
        unsigned char b = p[0];
        size_t n = 1, i;
        int ok = 1;
        if (b == '\r' && allow_newline && p[1] == '\n') {
            p++;
            continue;
        }
        if (b < 0x80) {
            if ((b < 0x20 && !(allow_newline && b == '\n')) || b == 0x7f) {
                b = ' ';
                changed = 1;
            }
        } else {
            unsigned char lo = 0x80, hi = 0xbf;
            /* Valid lead bytes and the range of the byte after them, which
             * excludes overlong forms, surrogates and code points > U+10FFFF. */
            if (b >= 0xc2 && b <= 0xdf) {
                n = 2;
            } else if (b >= 0xe0 && b <= 0xef) {
                n = 3;
                lo = b == 0xe0 ? 0xa0 : 0x80;
                hi = b == 0xed ? 0x9f : 0xbf;
            } else if (b >= 0xf0 && b <= 0xf4) {
                n = 4;
                lo = b == 0xf0 ? 0x90 : 0x80;
                hi = b == 0xf4 ? 0x8f : 0xbf;
            } else {
                ok = 0;
            }
            for (i = 1; ok && i < n; i++) {
                if (p[i] < (i == 1 ? lo : 0x80) || p[i] > (i == 1 ? hi : 0xbf))
                    ok = 0;
            }
            if (!ok) {
                n = 1;
                b = '?';
                changed = 1;
            }
        }
        if (o + n >= cap) {
            changed = 1;
            break;
        }
        if (n == 1)
            out[o] = (char)b;
        else
            memcpy(out + o, p, n);
        o += n;
        p += n;
    }
    /* trim surrounding whitespace */
    start = 0;
    end = o;
    while (start < end && (out[start] == ' ' || out[start] == '\n'))
        start++;
    while (end > start && (out[end - 1] == ' ' || out[end - 1] == '\n'))
        end--;
    memmove(out, out + start, end - start);
    out[end - start] = '\0';
    return changed;
}

/* out = a + b, cut to fit. */
static void join(char *out, size_t cap, const char *a, const char *b)
{
    size_t na = strlen(a), nb = strlen(b);
    if (na >= cap)
        na = cap - 1;
    if (nb >= cap - na)
        nb = cap - na - 1;
    memcpy(out, a, na);
    memcpy(out + na, b, nb);
    out[na + nb] = '\0';
}

static void trim_right(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
}

/* ---- conversion ---- */

static int add_user(void *ctx, const legacy_user *lu)
{
    mig *m = ctx;
    user_rec *r;
    store_user *u;
    char hash[sizeof lu->password];
    const char *src;
    size_t hn;
    int cost, changed;
    if (lu->cid < 1 || lu->cid > INT_MAX) {
        m->skipped++;
        if (detail(m)) {
            note_begin(m, lu->cid);
            buf_puts(m->rep, "CID out of range; skipped\n");
        }
        return 0;
    }
    if (m->n_users == m->cap_users) {
        size_t cap = m->cap_users ? m->cap_users * 2 : 256;
        user_rec *nu = realloc(m->users, cap * sizeof *nu);
        if (nu == NULL) {
            m->oom = 1;
            return -1;
        }
        m->users = nu;
        m->cap_users = cap;
    }
    r = &m->users[m->n_users];
    memset(r, 0, sizeof *r);
    r->seq = m->n_users++;
    u = &r->u;
    u->cid = (int)lu->cid;

    /* v0.1 kept separate hashes for the web and for FSD clients. */
    src = lu->password;
    if (lu->fsd_password[0]) {
        m->dual_hash++;
        if (m->o->password == MIGRATE_PW_FSD || !lu->password[0])
            src = lu->fsd_password;
    }
    hn = strlen(src);
    if (hn >= sizeof hash)
        hn = sizeof hash - 1;
    memcpy(hash, src, hn);
    hash[hn] = '\0';
    trim_right(hash); /* PostgreSQL char(60) pads */
    cost = bcrypt_cost(slice_cstr(hash));
    if (cost < 0 || strlen(hash) >= sizeof u->password_hash) {
        m->no_password++;
        if (detail(m)) {
            note_begin(m, lu->cid);
            buf_puts(m->rep, "password is not a bcrypt hash; imported without one (set a new one under Users)\n");
        }
    } else {
        memcpy(u->password_hash, hash, strlen(hash) + 1);
        if (cost > BCRYPT_MAX_VERIFY_COST && detail(m)) {
            note_begin(m, lu->cid);
            buf_puts(m->rep, "bcrypt cost ");
            buf_put_i64(m->rep, cost);
            buf_puts(m->rep, " is above what logins accept; set a new password under Users\n");
        }
    }

    changed = clean_text(lu->first_name, u->first_name, sizeof u->first_name, 0);
    changed |= clean_text(lu->last_name, u->last_name, sizeof u->last_name, 0);
    changed |= clean_text(lu->email, u->email, sizeof u->email, 0);
    if (changed || lu->cut) {
        m->cut_text++;
        if (detail(m)) {
            note_begin(m, lu->cid);
            buf_puts(m->rep, "name or email shortened or cleaned to fit\n");
        }
    }

    u->network_rating = (int)lu->network_rating;
    if (lu->network_rating < -1 || lu->network_rating > 12) {
        m->bad_rating++;
        u->network_rating = 1;
        if (detail(m)) {
            note_begin(m, lu->cid);
            buf_puts(m->rep, "network rating ");
            buf_put_i64(m->rep, lu->network_rating);
            buf_puts(m->rep, " is out of range; imported as OBS\n");
        }
    }
    u->pilot_rating = lu->pilot_rating >= 0 && lu->pilot_rating <= 255 ? (int)lu->pilot_rating : 0;

    u->created_at = lu->created_at > 0 ? lu->created_at : (long long)time(NULL);
    u->updated_at = lu->updated_at > 0 ? lu->updated_at : u->created_at;
    /* Epoch 0 is what tokens from the Go releases carry: with the JWT secret
     * carried over, the old server's sessions and tokens stay valid. */
    u->token_epoch = 0;
    return 0;
}

static int add_config(void *ctx, const char *key, const char *value)
{
    mig *m = ctx;
    size_t i, n;
    for (i = 0; i < N_KNOWN; i++)
        if (strcmp(key, known_keys[i].key) == 0)
            break;
    if (i == N_KNOWN) {
        buf_puts(m->rep, "  setting ");
        buf_puts(m->rep, key);
        buf_puts(m->rep, ": no equivalent in this release; dropped\n");
        return 0;
    }
    if (m->config[i] != NULL)
        return 0; /* first one wins */
    n = strlen(value);
    if (i == 0 && (n < SETTINGS_JWT_SECRET_MIN || n >= known_keys[i].cap)) {
        buf_puts(m->rep, "  setting " SETTINGS_KEY_JWT_SECRET ": unusable length; a new secret will be generated, "
                         "so sessions from the old server end\n");
        return 0;
    }
    m->config[i] = malloc(known_keys[i].cap);
    if (m->config[i] == NULL) {
        m->oom = 1;
        return -1;
    }
    if (clean_text(value, m->config[i], known_keys[i].cap, i == 1) && i != 0) {
        buf_puts(m->rep, "  setting ");
        buf_puts(m->rep, key);
        buf_puts(m->rep, ": shortened or cleaned to fit\n");
    }
    return 0;
}

/* ---- JSON-lines export ---- */

/* String field: missing or null reads as "". Longer than out: cut, *cut set. */
static int json_field_str(const json_tok *t, int obj, const char *key, char *out, size_t cap, int *cut)
{
    char *tmp;
    int i = json_get(t, obj, key);
    size_t n;
    out[0] = '\0';
    if (i < 0 || t[i].kind == JSON_NULL)
        return 0;
    if (t[i].kind == JSON_NUMBER) { /* tolerate numeric text columns */
        n = t[i].raw.n < cap ? t[i].raw.n : cap - 1;
        memcpy(out, t[i].raw.p, n);
        out[n] = '\0';
        return 0;
    }
    if (t[i].raw.n < cap) /* decoding never lengthens a string */
        return json_string(&t[i], out, cap);
    tmp = malloc(t[i].raw.n + 1);
    if (tmp == NULL || json_string(&t[i], tmp, t[i].raw.n + 1) != 0) {
        free(tmp);
        return -1;
    }
    n = strlen(tmp);
    if (n >= cap) {
        /* cut at a character boundary */
        n = cap - 1;
        while (n > 0 && ((unsigned char)tmp[n] & 0xc0) == 0x80)
            n--;
        *cut = 1;
    }
    memcpy(out, tmp, n);
    out[n] = '\0';
    free(tmp);
    return 0;
}

static int json_field_int(const json_tok *t, int obj, const char *key, long long def, long long *out)
{
    int64_t v;
    int i = json_get(t, obj, key);
    *out = def;
    if (i < 0 || t[i].kind == JSON_NULL)
        return 0;
    if (json_int(&t[i], INT64_MIN, INT64_MAX, &v) != 0)
        return -1;
    *out = (long long)v;
    return 0;
}

static int export_line(mig *m, slice line, size_t lineno, json_tok *t, char *value_buf, size_t value_cap)
{
    char type[16], key[128], source[64];
    int typ, cut = 0;
    if (json_parse(line, t, LINE_TOKENS) < 1 || t[0].kind != JSON_OBJECT)
        goto bad;
    if (lineno == 1) {
        long long v;
        if (json_field_int(t, 0, "openfsd_export", 0, &v) != 0 || v != 1)
            goto bad;
        if (json_field_str(t, 0, "source", source, sizeof source, &cut) != 0)
            goto bad;
        join(m->kind, sizeof m->kind, "export from ", source[0] ? source : "an unknown release");
        return 0;
    }
    typ = json_get(t, 0, "type");
    if (typ < 0 || json_string(&t[typ], type, sizeof type) != 0)
        goto bad;
    if (strcmp(type, "user") == 0) {
        legacy_user u;
        memset(&u, 0, sizeof u);
        if (json_get(t, 0, "cid") < 0 || json_field_int(t, 0, "cid", 0, &u.cid) != 0 ||
            json_field_str(t, 0, "password", u.password, sizeof u.password, &u.cut) != 0 ||
            json_field_str(t, 0, "fsd_password", u.fsd_password, sizeof u.fsd_password, &u.cut) != 0 ||
            json_field_str(t, 0, "first_name", u.first_name, sizeof u.first_name, &u.cut) != 0 ||
            json_field_str(t, 0, "last_name", u.last_name, sizeof u.last_name, &u.cut) != 0 ||
            json_field_str(t, 0, "email", u.email, sizeof u.email, &u.cut) != 0 ||
            json_field_int(t, 0, "network_rating", 1, &u.network_rating) != 0 ||
            json_field_int(t, 0, "pilot_rating", 0, &u.pilot_rating) != 0 ||
            json_field_int(t, 0, "created_at", 0, &u.created_at) != 0 ||
            json_field_int(t, 0, "updated_at", 0, &u.updated_at) != 0)
            goto bad;
        return add_user(m, &u);
    }
    if (strcmp(type, "config") == 0) {
        if (json_field_str(t, 0, "key", key, sizeof key, &cut) != 0 ||
            json_field_str(t, 0, "value", value_buf, value_cap, &cut) != 0 || key[0] == '\0')
            goto bad;
        return add_config(m, key, value_buf);
    }
    return 0; /* a record type from a newer exporter: not ours to interpret */
bad:
    log_error("migrate: export line %lu is not a valid record", (unsigned long)lineno);
    return -1;
}

#define VALUE_CAP 4096 /* above every setting's size, so long values are cut there, with a note */

static int read_export(mig *m, FILE *f)
{
    buf line;
    json_tok *t = malloc(LINE_TOKENS * sizeof *t);
    char *value = malloc(VALUE_CAP);
    size_t lineno = 0;
    int c, rc = 0, eof = 0;
    if (t == NULL || value == NULL) {
        free(t);
        free(value);
        m->oom = 1;
        return -1;
    }
    buf_init(&line, LINE_MAX_BYTES);
    while (rc == 0 && !eof) {
        buf_reset(&line);
        while ((c = getc(f)) != EOF && c != '\n')
            buf_putc(&line, (char)c);
        eof = c == EOF;
        if (line.err) {
            log_error("migrate: export line %lu is longer than %u bytes", (unsigned long)(lineno + 1),
                      LINE_MAX_BYTES);
            rc = -1;
            break;
        }
        if (line.len && line.p[line.len - 1] == '\r')
            line.len--;
        if (line.len == 0)
            continue;
        lineno++;
        rc = export_line(m, buf_slice(&line), lineno, t, value, VALUE_CAP);
    }
    if (rc == 0 && ferror(f)) {
        log_error("migrate: read error");
        rc = -1;
    }
    if (rc == 0 && lineno == 0) {
        log_error("migrate: the export is empty");
        rc = -1;
    }
    buf_free(&line);
    free(t);
    free(value);
    return rc;
}

/* ---- target ---- */

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return 0;
    fclose(f);
    return 1;
}

static int sidecar(const char *target, const char *suffix, char *out, size_t cap)
{
    size_t a = strlen(target), b = strlen(suffix);
    if (a + b + 1 > cap)
        return -1;
    memcpy(out, target, a);
    memcpy(out + a, suffix, b + 1);
    return 0;
}

static void remove_db(const char *target)
{
    char p[4096];
    remove(target);
    if (sidecar(target, "-wal", p, sizeof p) == 0)
        remove(p);
    if (sidecar(target, "-shm", p, sizeof p) == 0)
        remove(p);
}

static int target_free(const char *target)
{
    char p[4096];
    if (file_exists(target))
        return 0;
    if (sidecar(target, "-wal", p, sizeof p) != 0 || file_exists(p))
        return 0;
    return 1;
}

static int cmp_rec(const void *a, const void *b)
{
    const user_rec *x = a, *y = b;
    if (x->u.cid != y->u.cid)
        return x->u.cid < y->u.cid ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

static int write_target(mig *m)
{
    store *d = store_open(m->o->target);
    size_t i;
    if (d == NULL)
        goto fail;
    if (store_begin(d) != 0)
        goto fail;
    for (i = 0; i < m->n_users; i++) {
        if (i > 0 && m->users[i].u.cid == m->users[i - 1].u.cid)
            continue;
        if (store_user_import(d, &m->users[i].u) != 0) {
            log_error("migrate: writing CID %d failed", m->users[i].u.cid);
            store_rollback(d);
            goto fail;
        }
    }
    for (i = 0; i < N_KNOWN; i++) {
        if (m->config[i] != NULL && store_config_set(d, known_keys[i].key, m->config[i]) != 0) {
            store_rollback(d);
            goto fail;
        }
    }
    if (store_commit(d) != 0) {
        store_rollback(d);
        goto fail;
    }
    store_close(d);
    return 0;
fail:
    store_close(d);
    remove_db(m->o->target);
    return -1;
}

/* ---- entry ---- */

static void summary(mig *m, buf *r, size_t imported)
{
    size_t i, n_cfg = 0;
    buf_puts(r, "accounts: ");
    buf_put_u64(r, imported);
    buf_puts(r, m->o->dry_run ? " to import" : " imported");
    if (m->skipped) {
        buf_puts(r, ", ");
        buf_put_u64(r, m->skipped);
        buf_puts(r, " skipped");
    }
    buf_putc(r, '\n');
    for (i = 0; i < m->n_users; i++) {
        const store_user *u = &m->users[i].u;
        if (u->network_rating >= 12 && (i == 0 || u->cid != m->users[i - 1].u.cid)) {
            buf_puts(r, "  administrator: CID ");
            buf_put_i64(r, u->cid);
            buf_putc(r, '\n');
        }
    }
    if (m->no_password) {
        buf_puts(r, "  ");
        buf_put_u64(r, m->no_password);
        buf_puts(r, " without a usable password\n");
    }
    if (m->dual_hash) {
        buf_puts(r, "  v0.1 accounts keep their ");
        buf_puts(r, m->o->password == MIGRATE_PW_FSD ? "FSD" : "web");
        buf_puts(r, " password for both FSD and the web (--password ");
        buf_puts(r, m->o->password == MIGRATE_PW_FSD ? "web" : "fsd");
        buf_puts(r, " picks the other)\n");
    }
    buf_puts(r, "settings:");
    for (i = 0; i < N_KNOWN; i++) {
        if (m->config[i] != NULL) {
            buf_puts(r, n_cfg++ ? ", " : " ");
            buf_puts(r, known_keys[i].key);
        }
    }
    buf_puts(r, n_cfg ? "\n" : " none\n");
}

static int read_source(mig *m)
{
    unsigned char head[16];
    int is_sqlite = 0, rc;
    FILE *f = strcmp(m->o->source, "-") == 0 ? stdin : fopen(m->o->source, "rb");
    if (f == NULL) {
        log_error("migrate: cannot open %s", m->o->source);
        return -1;
    }
    if (f != stdin) {
        is_sqlite = fread(head, 1, sizeof head, f) == sizeof head && memcmp(head, "SQLite format 3", 16) == 0;
        rewind(f);
    }
    if (is_sqlite) {
        legacy_sink sink;
        fclose(f);
        sink.ctx = m;
        sink.user = add_user;
        sink.config = add_config;
        rc = legacy_read_sqlite(m->o->source, &sink, m->kind, sizeof m->kind);
        if (rc == LEGACY_NOT_LEGACY)
            log_error("migrate: %s is not a database from an earlier openfsd release", m->o->source);
    } else {
        rc = read_export(m, f);
        if (f != stdin)
            fclose(f);
    }
    if (rc == 0 && m->oom) {
        log_error("migrate: out of memory");
        rc = -1;
    }
    return rc == 0 ? 0 : -1;
}

int migrate_run(const migrate_opts *o, buf *report)
{
    mig m;
    buf notes;
    int rc = -1;
    size_t i, imported = 0;

    memset(&m, 0, sizeof m);
    m.o = o;
    buf_init(&notes, 1u << 20);
    m.rep = &notes;

    if (!o->dry_run && !target_free(o->target)) {
        log_error("migrate: %s already exists; migrate into a new file", o->target);
        goto out;
    }
    if (read_source(&m) != 0)
        goto out;

    /* Duplicate CIDs (possible in an export): keep the first. */
    qsort(m.users, m.n_users, sizeof *m.users, cmp_rec);
    for (i = 0; i < m.n_users; i++) {
        if (i > 0 && m.users[i].u.cid == m.users[i - 1].u.cid) {
            m.skipped++;
            if (detail(&m)) {
                note_begin(&m, m.users[i].u.cid);
                buf_puts(&notes, "duplicate CID; kept the first\n");
            }
            continue;
        }
        imported++;
    }
    if (m.details_dropped) {
        buf_puts(&notes, "  ... and ");
        buf_put_u64(&notes, m.details_dropped);
        buf_puts(&notes, " more\n");
    }
    if (!o->dry_run && write_target(&m) != 0)
        goto out;

    buf_puts(report, "source: ");
    buf_puts(report, m.kind);
    buf_putc(report, '\n');
    buf_put_slice(report, buf_slice(&notes));
    summary(&m, report, imported);
    if (o->dry_run) {
        buf_puts(report, "dry run: nothing written\n");
    } else {
        buf_puts(report, "wrote ");
        buf_puts(report, o->target);
        buf_putc(report, '\n');
    }
    rc = 0;
out:
    buf_free(&notes);
    for (i = 0; i < N_KNOWN; i++)
        free(m.config[i]);
    free(m.users);
    return rc;
}

/* SQLite persistence: users, config, web sessions, API tokens.
 *
 * One connection guarded by a mutex; every function is thread-safe. Call
 * from worker jobs (or at startup), never from the event loop while serving.
 * Return values: 0 = ok, DB_NOT_FOUND, DB_CONFLICT, or -1 = error (logged).
 */
#ifndef OPENFSD_DB_DB_H
#define OPENFSD_DB_DB_H

#include <stddef.h>

#define DB_NOT_FOUND 1
#define DB_CONFLICT 2

#define DB_NAME_MAX 64
#define DB_EMAIL_MAX 128
#define DB_HASH_MAX 64
#define DB_SCHEMA_VERSION 3

typedef struct db db;

typedef struct {
    int cid;
    char password_hash[DB_HASH_MAX];
    char first_name[DB_NAME_MAX];
    char last_name[DB_NAME_MAX];
    char email[DB_EMAIL_MAX];
    int network_rating;
    int pilot_rating;
    int token_epoch;     /* bump to invalidate every JWT issued for this user */
    long long created_at, updated_at;
} db_user;

/* Open (creating if needed) and migrate. NULL on failure. ":memory:" works. */
db *db_open(const char *path);
void db_close(db *d);

/* ---- users ---- */
int db_user_get(db *d, int cid, db_user *out);
/* Inserts; if u->cid == 0 a new CID is assigned and written back. If
 * u->token_epoch == 0 a random nonzero epoch is chosen and written back. */
int db_user_create(db *d, db_user *u);
/* Inserts a user exactly as given: cid (required), timestamps and token
 * epoch. For migrating accounts from earlier releases. */
int db_user_import(db *d, const db_user *u);
/* Updates every column except cid and created_at. */
int db_user_update(db *d, const db_user *u);
int db_user_delete(db *d, int cid);
int db_user_count(db *d, int *out);
/* Search by CID prefix or name/email substring (empty query = all), ordered
 * by CID. Fills up to `cap` users; *total is the full match count. */
int db_user_list(db *d, const char *query, int offset, db_user *out, int cap, int *n, int *total);

/* An explicit transaction around several calls. Single-threaded use only:
 * other threads' calls would join it. */
int db_begin(db *d);
int db_commit(db *d);
int db_rollback(db *d);

/* ---- config (key/value; main's key names) ---- */
int db_config_get(db *d, const char *key, char *out, size_t cap);
int db_config_set(db *d, const char *key, const char *value);
/* Call fn for every row, ordered by key. */
int db_config_each(db *d, void (*fn)(void *ctx, const char *key, const char *value), void *ctx);

/* ---- web sessions (id and csrf are random; only the id's hash is stored) ---- */
int db_session_create(db *d, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                      long long expires_at);
int db_session_get(db *d, const unsigned char id_hash[32], int *cid, unsigned char csrf[32], long long *expires_at);
int db_session_delete(db *d, const unsigned char id_hash[32]);
int db_session_delete_cid(db *d, int cid);
int db_session_purge(db *d, long long now);

/* ---- API tokens ---- */
typedef struct {
    long long id;
    int cid;
    char name[DB_NAME_MAX];
    long long created_at, expires_at, last_used_at; /* 0 = none */
} db_token;

int db_token_create(db *d, int cid, const char *name, const unsigned char hash[32], long long expires_at,
                    long long *id);
/* Finds an unexpired token by hash and stamps last_used_at. */
int db_token_find(db *d, const unsigned char hash[32], long long now, db_token *out);
int db_token_list(db *d, int cid, db_token *out, int cap, int *n);
int db_token_delete(db *d, long long id, int cid);
int db_token_delete_cid(db *d, int cid);
/* Delete tokens whose expiry has passed (expires_at 0 = never). */
int db_token_purge(db *d, long long now);
int db_token_count(db *d, int cid, int *out);
/* Delete a user's sessions except `keep` (may be NULL). */
int db_session_delete_cid_except(db *d, int cid, const unsigned char keep[32]);

#endif

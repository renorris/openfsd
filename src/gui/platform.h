/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's operating-system helpers: child processes (curl, ditto,
 * rm for updates; map windows and adapters for the launcher), the running
 * binary's path, replacing files, opening a web page, the key store, where
 * programs are installed, openfsd:// links and the running launcher's lock.
 * With backend_glfw.c, the client's only platform code (POSIX and Win32).
 * Paths are UTF-8.
 */
#ifndef OPENFSD_GUI_PLATFORM_H
#define OPENFSD_GUI_PLATFORM_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "core/text.h"
#include "text/gui.h"

#ifdef _WIN32
#define PLAT_SEP "\\"
#else
#define PLAT_SEP "/"
#endif
int plat_is_windows(void);
/* The language this computer shows its user, a tag ("de-AT"; as it is in the
 * environment on Linux: "de_AT.UTF-8"). 0, or -1: not known. */
int plat_language(char *out, size_t cap);

typedef struct plat_proc plat_proc;

/* Start argv[0] (a full path; on POSIX a bare name is looked up in PATH)
 * with argv, no window, stdout and stderr into the files out_path and
 * err_path (NULL: discarded). NULL if it could not start. */
plat_proc *plat_spawn(const char *const *argv, const char *out_path, const char *err_path);
/* 0 while it runs; 1 once it ended: *code is its exit status (-1 if it was
 * killed) and p is freed. */
int plat_poll(plat_proc *p, int *code);
/* Stop it and free p. */
void plat_kill(plat_proc *p);
/* plat_spawn with `input` (n bytes) on the child's standard input, which is
 * then closed, and its output discarded: the launcher starts a map window
 * this way, its password on stdin. NULL if it could not start. */
plat_proc *plat_spawn_input(const char *const *argv, const char *input, size_t n);
/* Forget p and leave the child running (it outlives this process). */
void plat_release(plat_proc *p);

/* The windows of a program that p is, or that it started (or one of those
 * did): "a window" is one with a place of its own on the taskbar, not a
 * tool window or a dialog of another one. Only Windows says so. */
/* A second hold on p, to ask with after p has ended or was released. NULL:
 * this system does not say (then so do the next two). Free it with
 * plat_release. */
plat_proc *plat_follow(const plat_proc *p);
int plat_window(const plat_proc *p); /* 1 there is one, 0 none, -1 the system does not say */
/* Bring that window to the front, if plat_in_front(): never from another
 * program that the user has gone to. A minimised one stays so. */
void plat_raise(const plat_proc *p);
/* 1 if a window of this very process is the one the user works in. */
int plat_in_front(void);
/* Start argv and leave it running on its own (the relaunch). 0 or -1. */
int plat_detach(const char *const *argv);
/* Seconds since the file last changed: 0, or -1 if it is not there. */
int plat_age_s(const char *path, double *age);

/* The OS key store, for the launcher's saved passwords: the Windows
 * Credential Manager, the macOS Keychain, or the Secret Service (GNOME
 * Keyring, KWallet) through libsecret, loaded when it is installed. A
 * secret is named by `account` (the launcher uses "NETWORK:CID") under the
 * service "openfsd-client"; `label` is what the store's own window shows.
 * The calls may block briefly (the store may ask the user to unlock it). */
enum { PLAT_STORE_NONE = 0, PLAT_STORE_KEYCHAIN, PLAT_STORE_WINDOWS, PLAT_STORE_KEYRING };
int plat_secret_store(void); /* PLAT_STORE_*: which one this computer has */
int plat_secret_set(const char *account, const char *label, const char *secret); /* 0 or -1 */
int plat_secret_get(const char *account, char *out, size_t cap); /* 1 found, 0 none, -1 error */
int plat_secret_delete(const char *account);                     /* 0 (also when there is none) or -1 */

/* This running binary's full path. 0 or -1. */
int plat_self_path(char *out, size_t cap);
/* curl's path: the system's (macOS /usr/bin/curl, Windows System32\curl.exe),
 * else "curl" from PATH. */
const char *plat_curl(void);

/* rename(2), replacing `to`; on Windows also a running executable (it may
 * be renamed, never deleted). 0 or -1. */
int plat_rename(const char *from, const char *to);
int plat_remove(const char *path);
/* A directory and everything in it, as far as it goes (on Windows a file a
 * running program holds stays). 0, or -1 if anything stayed. */
int plat_remove_tree(const char *path);
/* 1 if a program runs from this directory, or has a file in it loaded or
 * open: removing it would take the rest of its files away. Only Windows
 * says so; elsewhere 0. */
int plat_tree_held(const char *path);
/* 1 if path exists (*size set when it is a file and size not NULL). */
int plat_exists(const char *path, uint64_t *size);
/* A directory that may be created (and its parents' existence assumed). */
int plat_mkdir(const char *path);
/* What is in a directory: fn for each entry (not "." and ".."), in no order.
 * 0, or -1 if it cannot be read. */
int plat_list(const char *path, void (*fn)(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime),
              void *ud);
/* Where a file dialog can start: the user's home, documents, desktop and
 * downloads, and on Windows every drive ("C:\\"); those that are there. fn
 * gets a name for people and the path. */
void plat_places(void (*fn)(void *ud, const char *name, const char *path), void *ud);
/* The user's home directory. 0 or -1. */
int plat_home(char *out, size_t cap);
/* Where browsers put what they download, below the home folder: 0, or -1 if there is no such folder. */
int plat_downloads(char *out, size_t cap);
/* Mark a file executable (POSIX 0755; nothing on Windows). */
int plat_make_exec(const char *path);
FILE *plat_fopen(const char *path, const char *mode);
/* A file of the user's: n bytes at path, all of them or nothing (written
 * beside it, then put in its place). Where path is a link, what it points to
 * is written and the link stays; a file that is there keeps its mode. 0,
 * PLAT_READ_ONLY when nobody is to write it (nothing was), or -1. */
enum { PLAT_READ_ONLY = -2 };
int plat_save(const char *path, const void *data, size_t n);
/* Open a web page in the user's browser. 0 or -1. */
int plat_open_url(const char *url);

/* Tell the user something when there is no window to say it in (Windows: a
 * message box, since nobody sees its stderr; elsewhere nothing). */
void plat_alert(const char *title, const char *text);
/* For it, when no window opens. */
#define CANNOT_OPEN T(gui_common_cannot_open_window)

/* ---- a terminal (--sweatbox-cli) ---- */

/* The standard streams, and the terminal itself. On Windows the client is no
 * console program: what it prints goes to the console it was started from
 * (which does not wait for it), and typed: a person writes commands, for
 * which it opens a console of its own. Whatever is a pipe or a file stays so.
 * Returns what is there. From then on Ctrl+C and the like only set
 * plat_term_stopped(). */
enum { PLAT_TERM_IN = 1,   /* the input is a person's keyboard */
       PLAT_TERM_OUT = 2,  /* the output is seen, not a pipe or file */
       PLAT_TERM_ERR = 4,
       PLAT_TERM_OWN = 8,  /* the window goes when the program ends */
       PLAT_TERM_PLAIN = 16 /* it knows no escape sequences: no colours, nothing drawn in place */ };
unsigned plat_term_open(int typed);
void plat_term_close(void); /* as it was before */
/* Keys come one by one and are not shown. 0, or -1: this terminal cannot. */
int plat_term_raw(int on);
/* What has come in, without waiting: bytes (keys as a VT terminal sends them),
 * 0 nothing yet, -1 the end. */
int plat_term_read(char *out, size_t cap);
/* UTF-8, all of it. 0, or -1: nobody reads it any more. PLAT_TERM_IN: to the
 * terminal, also when the output goes elsewhere. */
int plat_term_write(int to, const char *p, size_t n);
void plat_term_size(int *w, int *h);
int plat_term_stopped(void);

/* ---- where programs are installed (adapters.h's gad_probe) ---- */

/* The environment's `name`. 0, or -1 if it is not set or does not fit. */
int plat_env(const char *name, char *out, size_t cap);
/* Windows; elsewhere they find nothing. A string in the registry (HKCU, then
 * HKLM and its 32-bit half); the directory of the i-th installed program
 * whose name begins with `listed`. 0 or -1. */
int plat_reg_string(const char *key, const char *value, char *out, size_t cap);
int plat_installed(const char *listed, int i, char *dir, size_t cap);
/* The version of a program file (Windows) or an application (macOS: the
 * bundle, "4.0.0-beta.9"). 0 or -1. */
int plat_file_version(const char *path, char *out, size_t cap);

/* ---- one launcher, and the links that open it ---- */

/* Take the lock file at path for this process, until it ends or plat_unlock:
 * 1, 0 if another process has it, -1 if it cannot be made. */
int plat_lock(const char *path);
void plat_unlock(void);
/* Let another process of ours bring its window to the front (Windows gives
 * that right to the program the user just started). */
void plat_allow_front(void);
/* macOS hands a clicked link to the running app as an event, not on a
 * command line: call fn with each. Before the window opens. Nothing
 * elsewhere. */
void plat_on_url(void (*fn)(void *ud, const char *url), void *ud);
/* A client that updated itself from before openfsd:// links: register them
 * for the installed program, as its installer now does (the Windows
 * installer's entry, or the Linux applications menu). Nothing for a copy
 * that was not installed. */
void plat_register_links(void);

#endif
